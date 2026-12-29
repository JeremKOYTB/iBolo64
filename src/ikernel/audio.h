// SPDX-License-Identifier: GPL-3.0-or-later

// The kernel's side of the phone's speaker, microphone and haptic motor: the memory and the calls of IOKit's
// IOAudio2Device, which iOS's own audio driver (BuiltinAudioPlugin) uses. Each device has one
// stream, a ring of samples that the session's host plays or fills (wrappers/sound_host.h).
#pragma once
#include <atomic>
#include <cstdint>

namespace idw::ikernel::audio {

// iOS plays its haptics as a waveform on the actuator.
enum Device : uint32_t { kSpeaker, kMicrophone, kActuator, kDevices };

inline constexpr uint32_t kRate = 48000;
inline constexpr uint32_t kRingFrames = 16384;
inline constexpr uint32_t kStream = 1;  // every device's only stream
inline constexpr const char* uid_of(Device d) { return d == kSpeaker ? "Speaker" : d == kMicrophone ? "DigitalMic" : "Actuator"; }
inline constexpr uint32_t channels_of(Device d) { return d == kSpeaker ? 2 : 1; }
inline constexpr uint32_t frame_size(Device d) { return channels_of(d) * sizeof(float); }

// What the driver reads the device's clock from: when the sample `sample` was, or will be, at the
// device. Told anew each time the ring starts over.
struct Clock {
  std::atomic<uint64_t> sample, time;  // time: as mach_absolute_time() has it
  std::atomic<uint64_t> seed;          // another one: the samples are counted from 0 again
  std::atomic<uint64_t> reserved, client;
};

// Called once in every process.
bool init();

// A guest's calls, with IOKit's results. A device runs while one of its connections has it running.
int32_t call(Device device, uint64_t connection, uint32_t selector);
void close(Device device, uint64_t connection);
// Memory of a user client: the clock, or a stream's ring. 0: there is no such one.
uint64_t map(Device device, uint32_t type, uint64_t* size);
void unmap(Device device, uint32_t type, uint64_t address);

// The host's side.
struct Ring {
  float* samples;
  Clock* clock;
};
bool attach(Device device, Ring* out);
bool wanted(Device device);        // is it to run?
void wait_wanted(Device device, bool now);  // until wanted() is another than `now`
void told(Device device, bool running);     // the clock runs, or has stopped

}  // namespace idw::ikernel::audio
