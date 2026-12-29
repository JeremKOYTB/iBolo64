// SPDX-License-Identifier: GPL-3.0-or-later

#include <initguid.h>
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>

#include "wrappers/sound_host.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

#include "base/log.h"
#include "base/microphone_choice.h"
#include "base/sound_choice.h"
#include "ikernel/audio.h"
#include "ikernel/commpage.h"
#include "xnu/signals.h"

namespace idw::sound_host {
namespace {

namespace audio = ikernel::audio;
using ikernel::commpage::absolute_time;

constexpr uint64_t kTicksPerFrame = ikernel::commpage::kFrequency / audio::kRate;
static_assert(kTicksPerFrame * audio::kRate == ikernel::commpage::kFrequency);
constexpr REFERENCE_TIME kBuffer = 400000;  // 40 ms, in 100 ns

template <typename T>
class Com {
 public:
  ~Com() { if (p_) p_->Release(); }
  T* operator->() const { return p_; }
  T** out() { reset(); return &p_; }
  void** any() { return reinterpret_cast<void**>(out()); }
  void reset() { if (p_) std::exchange(p_, nullptr)->Release(); }
  explicit operator bool() const { return p_; }

 private:
  T* p_ = nullptr;
};

std::wstring g_root;

// Hears from Windows when another device becomes the default one.
class DefaultDevices final : public IMMNotificationClient {
 public:
  void watch() {
    static Com<IMMDeviceEnumerator> devices;  // for good
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), devices.any())))
      devices->RegisterEndpointNotificationCallback(this);
  }
  uint32_t changes(EDataFlow flow) const { return changes_[flow].load(); }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (role == eConsole && (flow == eRender || flow == eCapture)) changes_[flow].fetch_add(1);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    const bool known = id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient);
    *out = known ? this : nullptr;
    return known ? S_OK : E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }

 private:
  std::atomic<uint32_t> changes_[2] = {};
};
DefaultDevices g_defaults;

// The guest's time of a moment as WASAPI has it: QueryPerformanceCounter(), in 100 ns.
uint64_t guest_time(uint64_t in_100ns) { return in_100ns * (ikernel::commpage::kFrequency / 1000000) / 10; }

// One device's samples on their way between its ring and the PC.
class Stream {
 public:
  Stream(audio::Device device, const audio::Ring& ring) : device_(device), ring_(ring) {}

  // Until the guest stops the device.
  void run() {
    at_ = 0;
    memset(ring_.samples, 0, size_t{audio::kRingFrames} * audio::frame_size(device_));
    ring_.clock->seed.fetch_add(1);
    // A PC has no motor. A microphone may be switched off and on again meanwhile.
    while (audio::wanted(device_))
      if (device_ == audio::kActuator || off() || !sound()) silence();
  }
  ~Stream() { if (ready_) CloseHandle(ready_); }

 private:
  // The user does not want it now.
  bool unwanted() {
    constexpr ULONGLONG kLook = 250;
    if (device_ == audio::kActuator || g_root.empty()) return false;
    if (const ULONGLONG now = GetTickCount64(); !looked_ || now - looked_ >= kLook) {
      looked_ = now;
      unwanted_ = !(device_ == audio::kSpeaker ? sound_choice::read(g_root) : microphone_choice::read(g_root));
    }
    return unwanted_;
  }
  // The microphone is closed then. The speaker goes on, silent.
  bool off() { return device_ == audio::kMicrophone && unwanted(); }

  EDataFlow flow() const { return device_ == audio::kSpeaker ? eRender : eCapture; }

  // Until the device is to stop or another one is the default. False: the PC has none, or it is gone.
  bool sound() {
    const uint32_t changes = g_defaults.changes(flow());
    first_ = at_;
    bool works = open() && SUCCEEDED(client_->Start());
    if (works) {
      if (!at_) tell(0, absolute_time());
      audio::told(device_, true);
      missing_ = false;
      while (works && audio::wanted(device_) && !off() && g_defaults.changes(flow()) == changes) {
        WaitForSingleObject(ready_, 100);
        works = device_ == audio::kSpeaker ? play() : record();
      }
      client_->Stop();
    } else if (!std::exchange(missing_, true)) {
      logf("ikernel: the PC has no %s to use; iOS gets a silent one", device_ == audio::kSpeaker ? "speaker" : "microphone");
    }
    // Windows shows the microphone in use for as long as these are there.
    player_.reset();
    recorder_.reset();
    clock_.reset();
    client_.reset();
    return works;
  }

  bool open() {
    Com<IMMDeviceEnumerator> devices;
    Com<IMMDevice> device;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = static_cast<WORD>(audio::channels_of(device_));
    format.nSamplesPerSec = audio::kRate;
    format.wBitsPerSample = 32;
    format.nBlockAlign = static_cast<WORD>(audio::frame_size(device_));
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    if (!ready_) ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return ready_ &&
           SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), devices.any())) &&
           SUCCEEDED(devices->GetDefaultAudioEndpoint(flow(), eConsole, device.out())) &&
           SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client_.any())) &&
           SUCCEEDED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                         AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                             AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                         kBuffer, 0, &format, nullptr)) &&
           SUCCEEDED(client_->SetEventHandle(ready_)) && SUCCEEDED(client_->GetBufferSize(&buffer_frames_)) &&
           SUCCEEDED(client_->GetService(__uuidof(IAudioClock), clock_.any())) && SUCCEEDED(clock_->GetFrequency(&clock_rate_)) &&
           SUCCEEDED(device_ == audio::kSpeaker ? client_->GetService(__uuidof(IAudioRenderClient), player_.any())
                                                : client_->GetService(__uuidof(IAudioCaptureClient), recorder_.any()));
  }

  void tell(uint64_t sample, uint64_t time) {
    ring_.clock->sample.store(sample);
    ring_.clock->time.store(time);
  }

  // `use` gets each piece of the ring that the next frames lie in. `time` is the first frame's.
  template <typename Use>
  void pass(uint32_t frames, uint64_t time, Use use) {
    const uint32_t channels = audio::channels_of(device_);
    for (uint32_t done = 0; done < frames;) {
      const uint32_t place = static_cast<uint32_t>(at_ % audio::kRingFrames);
      if (!place && at_) tell(at_, time + done * kTicksPerFrame);
      const uint32_t count = std::min(frames - done, audio::kRingFrames - place);
      use(ring_.samples + size_t{place} * channels, size_t{done} * channels, size_t{count} * audio::frame_size(device_));
      done += count;
      at_ += count;
    }
  }

  bool play() {
    UINT32 waiting;
    BYTE* to;
    if (FAILED(client_->GetCurrentPadding(&waiting))) return false;
    const uint32_t frames = buffer_frames_ - waiting;
    if (!frames) return true;
    // A frame's time is a whole buffer before it is heard, so what is taken here is due by now.
    UINT64 heard, when;
    uint64_t time = absolute_time();
    if (SUCCEEDED(clock_->GetPosition(&heard, &when)) && heard) {
      const uint64_t heard_frames = heard * audio::kRate / clock_rate_;
      time = guest_time(when) + (at_ - first_ - heard_frames - buffer_frames_) * kTicksPerFrame;
    }
    if (FAILED(player_->GetBuffer(frames, &to))) return false;
    const bool silent = unwanted();
    pass(frames, time, [to, silent](float* ring, size_t offset, size_t bytes) {
      if (silent) memset(to + offset * sizeof(float), 0, bytes);
      else memcpy(to + offset * sizeof(float), ring, bytes);
      memset(ring, 0, bytes);  // a guest that is late is silent
    });
    return SUCCEEDED(player_->ReleaseBuffer(frames, 0));
  }

  bool record() {
    for (;;) {
      BYTE* from;
      UINT32 frames;
      DWORD flags;
      UINT64 when;
      const HRESULT result = recorder_->GetBuffer(&from, &frames, &flags, nullptr, &when);
      if (result == AUDCLNT_S_BUFFER_EMPTY) return true;
      if (FAILED(result)) return false;
      const bool silent = flags & AUDCLNT_BUFFERFLAGS_SILENT;
      const uint64_t time = flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR ? absolute_time() - frames * kTicksPerFrame : guest_time(when);
      if (!at_) tell(0, time);
      pass(frames, time, [from, silent](float* ring, size_t offset, size_t bytes) {
        if (silent) memset(ring, 0, bytes);
        else memcpy(ring, from + offset * sizeof(float), bytes);
      });
      if (FAILED(recorder_->ReleaseBuffer(frames))) return false;
    }
  }

  // The same clock, with nothing behind it, until the microphone is switched or it is time to look
  // for a device again.
  void silence() {
    constexpr ULONGLONG kLookAgain = 1000;
    const ULONGLONG began = GetTickCount64();
    const bool was_off = off();
    const uint64_t start = absolute_time() - at_ * kTicksPerFrame;
    if (!at_) tell(0, start);
    audio::told(device_, true);
    const bool looks = device_ != audio::kActuator && !was_off;
    while (audio::wanted(device_) && off() == was_off && !(looks && GetTickCount64() - began >= kLookAgain)) {
      Sleep(10);
      const uint64_t now = (absolute_time() - start) / kTicksPerFrame;
      pass(static_cast<uint32_t>(now - at_), start + at_ * kTicksPerFrame,
           [](float* ring, size_t, size_t bytes) { memset(ring, 0, bytes); });
    }
  }

  audio::Device device_;
  audio::Ring ring_;
  uint64_t at_ = 0;     // the next frame
  uint64_t first_ = 0;  // of those that the PC has got since its device was opened
  HANDLE ready_ = nullptr;
  ULONGLONG looked_ = 0;
  bool unwanted_ = false;
  bool missing_ = false;
  UINT32 buffer_frames_ = 0;
  UINT64 clock_rate_ = 1;
  Com<IAudioClient> client_;
  Com<IAudioClock> clock_;
  Com<IAudioRenderClient> player_;
  Com<IAudioCaptureClient> recorder_;
};

void* serve(void* argument) {
  const auto device = static_cast<audio::Device>(reinterpret_cast<uintptr_t>(argument));
  audio::Ring ring;
  DWORD task = 0;
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || !audio::attach(device, &ring)) {
    logf("ikernel: no sound (error %lu)", GetLastError());
    return nullptr;
  }
  if (device == audio::kSpeaker) g_defaults.watch();
  AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
  for (;;) {
    audio::wait_wanted(device, false);
    Stream(device, ring).run();
    audio::told(device, false);
  }
}

}  // namespace

bool start(const std::wstring& root) {
  g_root = root;
  for (uintptr_t i = 0; i < audio::kDevices; ++i)
    if (!idroid::start_kernel_thread(serve, reinterpret_cast<void*>(i))) return false;
  return true;
}

}  // namespace idw::sound_host
