// SPDX-License-Identifier: GPL-3.0-or-later

#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include "wrappers/camera_host.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/camera_choice.h"
#include "base/log.h"
#include "ikernel/channels.h"
#include "ikernel/commpage.h"
#include "xnu/gpu.h"
#include "xnu/proc.h"
#include "xnu/signals.h"

namespace idw::camera_host {
namespace {

namespace channels = ikernel::channels;

// What iOS gets, as from the phone's sensor: it lies on its side, 4:3. The capture profile that
// cli/settings.cpp has made names the same size.
constexpr uint32_t kWidth = 1440, kHeight = 1080;
constexpr size_t kLuma = size_t{kWidth} * kHeight, kPicture = kLuma * 3 / 2;

template <typename T>
class Com {
 public:
  Com() = default;
  Com(const Com&) = delete;
  ~Com() { reset(); }
  T* operator->() const { return p_; }
  T* get() const { return p_; }
  T** out() { reset(); return &p_; }
  explicit operator bool() const { return p_; }
  void reset() { if (p_) std::exchange(p_, nullptr)->Release(); }
  void swap(Com& other) { std::swap(p_, other.p_); }

 private:
  T* p_ = nullptr;
};

// An upright NV12 picture.
struct Upright {
  const uint8_t *luma, *chroma;
  uint32_t width, height, stride;
};

// Where the samples of one line lie in another of a different length, for linear interpolation.
struct Step {
  uint32_t at, next, part;  // of 256
};
std::vector<Step> steps(uint32_t from, uint32_t count, uint32_t samples, bool backwards) {
  std::vector<Step> out(samples);
  for (uint32_t i = 0; i < samples; ++i) {
    const double place = std::clamp((i + 0.5) * count / samples - 0.5, 0.0, count - 1.0);
    const auto at = static_cast<uint32_t>(place);
    out[backwards ? samples - 1 - i : i] = {from + at, from + std::min(at + 1, count - 1), static_cast<uint32_t>((place - at) * 256)};
  }
  return out;
}

// Turns the middle of an upright picture on its side, as the sensor of a phone held upright sees
// it: the top is at the left.
class Turner {
 public:
  void turn(const Upright& from, uint8_t* to) {
    if (from.width != width_ || from.height != height_) prepare(from.width, from.height);
    plane<1>(from.luma, from.stride, to, kWidth, kHeight, down_[0], across_[0]);
    plane<2>(from.chroma, from.stride, to + kLuma, kWidth / 2, kHeight / 2, down_[1], across_[1]);
  }

 private:
  void prepare(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
    uint32_t w = width, h = height;  // the part of 3:4 in the middle
    if (uint64_t{w} * kWidth > uint64_t{h} * kHeight) w = h * kHeight / kWidth & ~1u;
    else h = w * kWidth / kHeight & ~1u;
    const uint32_t left = (width - w) / 2 & ~1u, top = (height - h) / 2 & ~1u;
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t half = 1u << i;
      down_[i] = steps(top / half, h / half, kWidth / half, false);
      across_[i] = steps(left / half, w / half, kHeight / half, true);
    }
  }

  template <uint32_t kChannels>
  static void plane(const uint8_t* from, uint32_t stride, uint8_t* to, uint32_t width, uint32_t height, const std::vector<Step>& down,
                    const std::vector<Step>& across) {
    constexpr uint32_t kTile = 64;  // keeps the source's lines in the cache
    for (uint32_t top = 0; top < height; top += kTile)
      for (uint32_t left = 0; left < width; left += kTile)
        for (uint32_t y = top; y < std::min(top + kTile, height); ++y) {
          const Step u = across[y];
          uint8_t* out = to + (size_t{y} * width + left) * kChannels;
          for (uint32_t x = left; x < std::min(left + kTile, width); ++x) {
            const Step v = down[x];
            const uint8_t *a = from + size_t{v.at} * stride, *b = from + size_t{v.next} * stride;
            for (uint32_t c = 0; c < kChannels; ++c) {
              const uint32_t i = u.at * kChannels + c, j = u.next * kChannels + c;
              const uint32_t first = a[i] * (256 - u.part) + a[j] * u.part, second = b[i] * (256 - u.part) + b[j] * u.part;
              *out++ = static_cast<uint8_t>((first * (256 - v.part) + second * v.part + 0x8000) >> 16);
            }
          }
        }
  }

  uint32_t width_ = 0, height_ = 0;
  std::vector<Step> down_[2], across_[2];
};

class Source {
 public:
  virtual ~Source() = default;
  // Waits for the next picture. False: there will be no more.
  virtual bool next(uint8_t* picture) = 0;
};

// ---- the webcam ----

class Webcam : public Source {
 public:
  static std::unique_ptr<Source> open(HRESULT* result) {
    auto camera = std::make_unique<Webcam>();
    *result = camera->choose();
    if (FAILED(*result)) return nullptr;
    return camera;
  }
  ~Webcam() override {
    reader_.reset();
    if (media_) media_->Shutdown();
  }

  bool next(uint8_t* picture) override {
    constexpr int kMostWithout = 300;
    for (int i = 0; i < kMostWithout; ++i) {
      DWORD flags = 0;
      LONGLONG time;
      Com<IMFSample> sample;
      if (FAILED(reader_->ReadSample(kVideo, 0, nullptr, &flags, &time, sample.out())) ||
          (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
        return false;
      if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && FAILED(learn_size())) return false;
      if (sample) return turn(sample.get(), picture);
    }
    return false;
  }

 private:
  static constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
  struct Mode {
    UINT32 width = 0, height = 0, rate = 0, per = 1;
    // Lines count up to what iOS gets, and the picture must be smooth.
    uint64_t worth() const {
      if (!width || !height || !per) return 0;
      const uint64_t lines = std::min({height, width * kWidth / kHeight, kWidth});
      const uint64_t speed = std::min<uint64_t>((rate + per / 2) / per, 30);
      return speed >= 24 ? lines << 32 | (~uint32_t{width * height} & 0xFFFFFFFF) : speed << 16 | lines;
    }
  };

  // The best picture of all webcams. A camera for faces only has small ones.
  HRESULT choose() {
    Com<IMFAttributes> kind;
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    HRESULT result = MFCreateAttributes(kind.out(), 1);
    if (SUCCEEDED(result)) result = kind->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (SUCCEEDED(result)) result = MFEnumDeviceSources(kind.get(), &devices, &count);
    if (FAILED(result)) return result;
    result = MF_E_NO_CAPTURE_DEVICES_AVAILABLE;
    Mode best;
    for (UINT32 i = 0; i < count; ++i) {
      Com<IMFMediaSource> media;
      Com<IMFSourceReader> reader;
      Mode mode;
      HRESULT opened = devices[i]->ActivateObject(IID_PPV_ARGS(media.out()));
      if (SUCCEEDED(opened)) opened = read_from(media.get(), reader.out());
      if (SUCCEEDED(opened)) {
        Com<IMFMediaType> type;
        for (DWORD k = 0; SUCCEEDED(reader->GetNativeMediaType(kVideo, k, type.out())); ++k) {
          Mode m;
          if (FAILED(MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &m.width, &m.height)) ||
              FAILED(MFGetAttributeRatio(type.get(), MF_MT_FRAME_RATE, &m.rate, &m.per)))
            continue;
          if (m.worth() > mode.worth()) mode = m;
        }
      }
      if (mode.worth() > best.worth()) {
        best = mode;
        media.swap(media_);
        reader.swap(reader_);
        result = S_OK;
      } else if (FAILED(opened) && !media_) {
        result = opened;
      }
      reader.reset();
      if (media) media->Shutdown();
      devices[i]->Release();
    }
    CoTaskMemFree(devices);
    return SUCCEEDED(result) ? set(best) : result;
  }

  static HRESULT read_from(IMFMediaSource* media, IMFSourceReader** reader) {
    Com<IMFAttributes> how;
    HRESULT result = MFCreateAttributes(how.out(), 1);
    if (SUCCEEDED(result)) result = how->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(result)) result = MFCreateSourceReaderFromMediaSource(media, how.get(), reader);
    return result;
  }

  HRESULT set(const Mode& mode) {
    Com<IMFMediaType> type;
    HRESULT result = MFCreateMediaType(type.out());
    if (SUCCEEDED(result)) result = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result)) result = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(result)) result = MFSetAttributeSize(type.get(), MF_MT_FRAME_SIZE, mode.width, mode.height);
    if (SUCCEEDED(result)) result = MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, mode.rate, mode.per);
    if (SUCCEEDED(result)) result = reader_->SetCurrentMediaType(kVideo, nullptr, type.get());
    if (SUCCEEDED(result)) result = learn_size();
    if (SUCCEEDED(result)) logf("ikernel: the camera shows the webcam, %u x %u, %u pictures a second", width_, height_, (mode.rate + mode.per / 2) / mode.per);
    return result;
  }

  HRESULT learn_size() {
    Com<IMFMediaType> type;
    HRESULT result = reader_->GetCurrentMediaType(kVideo, type.out());
    if (SUCCEEDED(result)) result = MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &width_, &height_);
    if (FAILED(result)) return result;
    UINT32 stride = 0;
    stride_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && static_cast<INT32>(stride) >= static_cast<INT32>(width_) ? stride : width_;
    return width_ >= 16 && height_ >= 16 ? S_OK : MF_E_INVALIDMEDIATYPE;
  }

  bool turn(IMFSample* sample, uint8_t* picture) {
    Com<IMFMediaBuffer> buffer;
    BYTE* data;
    DWORD size;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.out())) || FAILED(buffer->Lock(&data, nullptr, &size))) return false;
    // A decoder may add lines below the picture; the colours follow them.
    const uint32_t lines = static_cast<uint32_t>(uint64_t{size} * 2 / 3 / stride_);
    const bool whole = lines >= height_;
    if (whole) turner_.turn({data, data + size_t{lines} * stride_, width_, height_, stride_}, picture);
    buffer->Unlock();
    return whole;
  }

  Com<IMFMediaSource> media_;
  Com<IMFSourceReader> reader_;
  UINT32 width_ = 0, height_ = 0, stride_ = 0;
  Turner turner_;
};

// ---- the test picture ----

// Upright: eight bars of colour with a white square at the top left, and a line that goes down
// once in four seconds.
class TestPicture : public Source {
 public:
  TestPicture() : data_(size_t{kAcross} * kDown * 3 / 2), start_(GetTickCount64()) {
    logf("ikernel: the camera shows a test picture");
  }
  bool next(uint8_t* picture) override {
    constexpr uint64_t kPicturesPerSecond = 30, kTurn = 120;
    const uint64_t due = start_ + ++count_ * 1000 / kPicturesPerSecond, now = GetTickCount64();
    if (due > now) Sleep(static_cast<DWORD>(due - now));
    else if (now - due > 1000) start_ = now, count_ = 0;
    draw(static_cast<uint32_t>(count_ % kTurn * (kDown - kLine) / kTurn));
    turner_.turn({data_.data(), data_.data() + size_t{kAcross} * kDown, kAcross, kDown, kAcross}, picture);
    return true;
  }

 private:
  static constexpr uint32_t kAcross = 810, kDown = 1080, kLine = 12, kSquare = 120;
  void draw(uint32_t line) {
    // White, yellow, cyan, green, magenta, red, blue, black.
    static constexpr uint8_t kBars[8][3] = {{180, 128, 128}, {162, 44, 142}, {131, 156, 44}, {112, 72, 58},
                                            {84, 184, 198},  {65, 100, 212}, {35, 212, 114}, {16, 128, 128}};
    static constexpr uint8_t kWhite[3] = {235, 128, 128};
    const auto colour = [&](uint32_t x, uint32_t y) -> const uint8_t* {
      return (x < kSquare && y < kSquare) || (y >= line && y < line + kLine) ? kWhite : kBars[x * 8 / kAcross];
    };
    for (uint32_t y = 0; y < kDown; ++y)
      for (uint32_t x = 0; x < kAcross; ++x) data_[size_t{y} * kAcross + x] = colour(x, y)[0];
    uint8_t* out = data_.data() + size_t{kAcross} * kDown;
    for (uint32_t y = 0; y < kDown; y += 2)
      for (uint32_t x = 0; x < kAcross; x += 2) {
        const uint8_t* const c = colour(x, y);
        *out++ = c[1];
        *out++ = c[2];
      }
  }

  std::vector<uint8_t> data_;
  uint64_t start_, count_ = 0;
  Turner turner_;
};

// ---- iOS ----

std::wstring g_root;

// The provider's connection. It hears the sizes of the pictures once, and then of each: a byte (1:
// this one is a photo), the time in ns, and the picture. It says 1 when the shutter is pressed.
class Viewer {
 public:
  bool there() const { return line_; }

  // Takes in what has changed. The newest connection is the one that counts.
  void look() {
    for (const uint32_t id : channels::take_changed_lines(channels::Host::kCamera)) {
      if (!channels::line_info(id).exists) continue;
      if (id != line_) {
        if (line_) channels::line_close(line_);
        line_ = id;
        photos_ = 0;
        const std::array<uint32_t, 4> sizes{kWidth, kHeight, kWidth, kHeight};
        channels::line_give(id, sizes.data(), sizeof sizes, {});
      }
      std::vector<uint8_t> said;
      while (channels::line_take(id, 64, &said, nullptr)) photos_ += static_cast<uint32_t>(std::count(said.begin(), said.end(), 1));
      const channels::LineInfo info = channels::line_info(id);
      if (!info.closed && !info.said_end) continue;
      channels::line_close(id);
      line_ = 0;
    }
  }

  // iOS misses a picture that it has no room for.
  void show(const std::vector<uint8_t>& picture) {
    constexpr size_t kPiece = 256 * 1024;  // others wait meanwhile
    std::array<uint8_t, 9> head{};
    if (channels::line_info(line_).room < head.size() + picture.size()) return;
    if (photos_) head[0] = 1, --photos_;
    const uint64_t time = static_cast<uint64_t>(static_cast<double>(ikernel::commpage::absolute_time()) * 1e9 / ikernel::commpage::kFrequency);
    memcpy(&head[1], &time, sizeof time);
    channels::line_give(line_, head.data(), head.size(), {});
    for (size_t at = 0; at < picture.size(); at += kPiece)
      channels::line_give(line_, picture.data() + at, std::min(kPiece, picture.size() - at), {});
  }

 private:
  uint32_t line_ = 0, photos_ = 0;
};

void* run(void*) {
  constexpr DWORD kAgain = 500;
  using camera_choice::Camera;
  constexpr ULONGLONG kLook = 1000;
  bool begun = false, webcams = false;
  Viewer viewer;
  ULONGLONG looked = 0;
  Camera choice = Camera::kOff;
  std::unique_ptr<Source> source;
  std::vector<uint8_t> picture(kPicture);
  HRESULT said = S_OK;
  for (uint32_t seen = 0;;) {
    viewer.look();
    if (!viewer.there()) {
      source.reset();
      said = S_OK;
      channels::wait_changed_lines(channels::Host::kCamera, &seen);
      continue;
    }
    if (!std::exchange(begun, true))
      webcams = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    if (const ULONGLONG now = GetTickCount64(); now - looked >= kLook) {
      looked = now;
      if (const Camera last = std::exchange(choice, camera_choice::read(g_root)); choice != last) source.reset();
    }
    if (!source) {
      HRESULT result = S_OK;
      if (choice == Camera::kTestPicture) source = std::make_unique<TestPicture>();
      else if (choice == Camera::kWebcam) result = webcams ? S_OK : MF_E_PLATFORM_NOT_INITIALIZED;
      else result = E_ACCESSDENIED;
      if (choice == Camera::kWebcam && webcams) source = Webcam::open(&result);
      if (!source) {
        // Another program may have it, or Windows' privacy settings forbid it; that can change.
        if (result != said && choice != Camera::kOff) logf("ikernel: the webcam cannot be used (error %#lx)", static_cast<unsigned long>(result));
        said = result;
        Sleep(kAgain);
        continue;
      }
    }
    if (source->next(picture.data())) {
      viewer.show(picture);
    } else {
      source.reset();
      Sleep(kAgain);
    }
  }
}

}  // namespace

bool installed(const std::wstring& root) {
  return GetFileAttributesW((root + L"\\System\\Library\\MediaCapture\\ISP.mediacapture").c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool start(const std::wstring& root) {
  g_root = root;
  if (!idroid::start_kernel_thread(run)) return false;
  channels::go_online(channels::Host::kCamera);
  return true;
}

void choice_changed() {
  const bool there = installed(g_root), was = idroid::gpu::set_camera(there);
  for (const idroid::proc::Work& p : idroid::proc::work())
    // The app Camera, too, when the provider has just come: it has not found a camera.
    if (p.path == "/usr/libexec/cameracaptured" || (there && !was && p.path.ends_with("/Camera.app/Camera")))
      idroid::proc::end_for_memory(p.pid, true);
}

}  // namespace idw::camera_host
