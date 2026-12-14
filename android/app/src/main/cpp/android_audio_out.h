// Android audio output shared by both cores (the Model 3 core in
// model3_stubs.cpp and the Model 1/2/System 32 core in multicore/android_audio.cpp).
//
// The cores produce 44.1 kHz audio, which each core's OutputAudio() mixes to
// interleaved stereo floats (int16 scale) and passes to Write(). From there:
// - SDL_AudioStream converts it to the opened device format and rate.
// - A ring buffer, read by the SDL audio callback, holds the queued audio.
//
// The cores feed audio in one of two ways:
// - Callback driven (Model 3 with its sound board on its own thread): the
//   audio callback wakes the sound board when the queue runs low, so the sound
//   card's clock paces it. Audio is passed through unchanged.
// - Frame driven (Model 1, Model 2, System 32, and Model 3 single-threaded):
//   one frame of audio per emulated video frame. The frame timer and the sound
//   card's clock never agree exactly, so without correction the queue drains
//   (gaps, crackles) or fills (growing delay, dropped audio). As in the
//   desktop's OSD/SDL/Audio.cpp, each frame is resampled by at most 0.5% (too
//   small to hear) to hold the queue at the target. After an under-run the
//   queue restarts with the target amount of silence, rather than playing
//   scraps of audio between gaps.
//
// Header only: each core's library gets its own copy.

#pragma once

#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace android_audio {

constexpr int kCoreRate = 44100;                 // the cores' output rate
constexpr unsigned kFrameDrivenTargetMs = 100;   // queued audio (output latency), frame driven
constexpr unsigned kCallbackTargetMs = 150;      // queued audio, callback driven: margin for the sound board thread
constexpr unsigned kRingMs = 1000;               // ring capacity: headroom for slow frames
constexpr double kMaxRateAdjust = 0.005;

using WakeFn = void (*)(void*);

struct Output {
  SDL_AudioDeviceID device = 0;
  SDL_AudioSpec spec{};
  SDL_AudioStream* stream = nullptr;
  SDL_mutex* mutex = nullptr;

  std::vector<uint8_t> ring;
  uint32_t ringRead = 0;
  uint32_t ringWrite = 0;
  uint32_t bytesPerSecond = 0;
  uint32_t deviceFrameBytes = 0;

  std::atomic<bool> enabled{true};
  std::atomic<bool> restart{true};    // set by the callback on an under-run (frame driven)
  std::atomic<WakeFn> wake{nullptr};
  std::atomic<void*> wakeData{nullptr};

  // Rate control (frame driven), touched only by the thread calling Write()
  double rateErrorFiltered = 0.0;
  double rateErrorIntegral = 0.0;
  double resamplePhase = -1.0;        // next output position, in input samples from the start of the next block
  float resamplePrev[2] = {0.0f, 0.0f};
  std::vector<float> resampled;
  std::vector<int16_t> s16;

  // Diagnostics, logged every 2 s
  std::atomic<uint32_t> underRuns{0};
  std::atomic<uint64_t> bytesPlayed{0};
  uint64_t statsStartMs = 0;
  uint32_t statsWrites = 0;
  uint64_t statsFramesIn = 0;
  uint64_t statsFramesOut = 0;
  double statsLastRate = 1.0;
};

inline Output& Out()
{
  static Output out;
  return out;
}

inline bool FrameDriven() { return Out().wake.load() == nullptr; }

inline uint32_t TargetBytes()
{
  const Output& o = Out();
  const unsigned ms = FrameDriven() ? kFrameDrivenTargetMs : kCallbackTargetMs;
  const uint64_t bytes = uint64_t(o.bytesPerSecond) * ms / 1000;
  return uint32_t(bytes - bytes % std::max<uint32_t>(1, o.deviceFrameBytes));
}

// Ring buffer, called with the mutex held. One byte is kept free to tell full from empty.
inline uint32_t RingUsed()
{
  const Output& o = Out();
  if (o.ring.empty())
    return 0;
  if (o.ringWrite >= o.ringRead)
    return o.ringWrite - o.ringRead;
  return uint32_t(o.ring.size()) - (o.ringRead - o.ringWrite);
}

inline void RingCopyIn(const uint8_t* data, uint32_t bytes)
{
  Output& o = Out();
  const uint32_t size = uint32_t(o.ring.size());
  while (bytes > 0) {
    const uint32_t chunk = std::min(bytes, size - o.ringWrite);
    if (data)
      std::memcpy(&o.ring[o.ringWrite], data, chunk);
    else
      std::memset(&o.ring[o.ringWrite], 0, chunk);
    o.ringWrite = (o.ringWrite + chunk) % size;
    if (data)
      data += chunk;
    bytes -= chunk;
  }
}

// data == nullptr writes silence. When full, the oldest audio is dropped
// (only after a long stall: rate control keeps the queue near the target).
inline void RingWrite(const uint8_t* data, uint32_t bytes)
{
  Output& o = Out();
  if (o.ring.empty() || bytes == 0)
    return;
  const uint32_t capacity = uint32_t(o.ring.size()) - 1;
  if (bytes > capacity) {
    if (data)
      data += bytes - capacity;
    bytes = capacity;
  }
  const uint32_t free = capacity - RingUsed();
  if (bytes > free) {
    uint32_t drop = bytes - free;
    drop += (o.deviceFrameBytes - drop % o.deviceFrameBytes) % o.deviceFrameBytes;   // keep whole sample frames
    o.ringRead = (o.ringRead + drop) % uint32_t(o.ring.size());
  }
  RingCopyIn(data, bytes);
}

inline uint32_t RingRead(uint8_t* out, uint32_t bytes)
{
  Output& o = Out();
  if (o.ring.empty())
    return 0;
  const uint32_t toRead = std::min(bytes, RingUsed());
  const uint32_t size = uint32_t(o.ring.size());
  uint32_t done = 0;
  while (done < toRead) {
    const uint32_t chunk = std::min(toRead - done, size - o.ringRead);
    std::memcpy(out + done, &o.ring[o.ringRead], chunk);
    o.ringRead = (o.ringRead + chunk) % size;
    done += chunk;
  }
  return toRead;
}

inline void SDLCALL AudioCallback(void*, Uint8* stream, int len)
{
  Output& o = Out();
  if (!o.enabled.load() || o.ring.empty() || !o.mutex) {
    std::memset(stream, 0, size_t(len));
    return;
  }
  SDL_LockMutex(o.mutex);
  const uint32_t got = RingRead(stream, uint32_t(len));
  const uint32_t usedAfterRead = RingUsed();
  SDL_UnlockMutex(o.mutex);
  o.bytesPlayed += uint32_t(len);
  if (got < uint32_t(len)) {
    o.underRuns++;
    std::memset(stream + got, 0, size_t(len) - got);
    if (FrameDriven())
      o.restart = true;
  }

  // Callback driven: wake the sound board thread when the queue runs low.
  WakeFn wake = o.wake.load();
  if (wake && usedAfterRead < TargetBytes() / 2)
    wake(o.wakeData.load());
}

inline void SetWake(WakeFn fn, void* data)
{
  Output& o = Out();
  o.wakeData = data;
  o.wake = fn;
  o.restart = true;
}

inline void SetEnabled(bool enabled) { Out().enabled = enabled; }

inline void Close()
{
  Output& o = Out();
  if (o.device != 0) {
    SDL_CloseAudioDevice(o.device);   // stops the callback
    o.device = 0;
  }
  if (o.stream) {
    SDL_FreeAudioStream(o.stream);
    o.stream = nullptr;
  }
  if (o.mutex) {
    SDL_DestroyMutex(o.mutex);
    o.mutex = nullptr;
  }
  o.ring.clear();
  o.ringRead = o.ringWrite = 0;
  o.bytesPerSecond = 0;
  o.deviceFrameBytes = 0;
}

inline bool Open()
{
  Output& o = Out();
  if (o.device != 0)
    return true;

  SDL_AudioSpec desired{};
  desired.freq = 48000;     // usual Android output rate; SDL may choose another
  desired.format = AUDIO_S16SYS;
  desired.channels = 2;
  desired.samples = 1024;   // ~21 ms per callback: small enough for the queue to stay smooth
  desired.callback = AudioCallback;

  o.device = SDL_OpenAudioDevice(nullptr, 0, &desired, &o.spec,
                                 SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_FORMAT_CHANGE | SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
  if (o.device == 0) {
    SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "SDL_OpenAudioDevice failed: %s", SDL_GetError());
    return false;
  }

  o.deviceFrameBytes = uint32_t(o.spec.channels) * uint32_t(SDL_AUDIO_BITSIZE(o.spec.format) / 8);
  o.bytesPerSecond = uint32_t(o.spec.freq) * o.deviceFrameBytes;
  const uint64_t ringBytes = uint64_t(o.bytesPerSecond) * kRingMs / 1000;
  o.ring.assign(size_t(ringBytes - ringBytes % o.deviceFrameBytes) + 1, 0);
  o.ringRead = o.ringWrite = 0;

  o.mutex = SDL_CreateMutex();
  o.stream = SDL_NewAudioStream(AUDIO_S16SYS, 2, kCoreRate, o.spec.format, o.spec.channels, o.spec.freq);
  if (!o.mutex || !o.stream) {
    SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "Audio setup failed: %s", SDL_GetError());
    Close();
    return false;
  }

  o.rateErrorFiltered = 0.0;
  o.rateErrorIntegral = 0.0;
  o.resamplePhase = -1.0;
  o.resamplePrev[0] = o.resamplePrev[1] = 0.0f;
  o.restart = true;

  SDL_Log("Audio: %d Hz, %d channels, %d samples per callback", o.spec.freq, o.spec.channels, o.spec.samples);
  SDL_PauseAudioDevice(o.device, 0);
  return true;
}

// The desktop's controller (OSD/SDL/Audio.cpp), with the gains doubled because
// the target here is twice as long, so that it settles the same way (about 10 s).
inline double UpdateRateControl(uint32_t queuedBytes, uint32_t targetBytes)
{
  Output& o = Out();
  const double error = (double(queuedBytes) - double(targetBytes)) / double(targetBytes);
  o.rateErrorFiltered += 0.1 * (error - o.rateErrorFiltered);
  o.rateErrorIntegral = std::max(-500.0, std::min(500.0, o.rateErrorIntegral + o.rateErrorFiltered));
  double adjust = 0.02 * o.rateErrorFiltered + 0.00002 * o.rateErrorIntegral;
  adjust = std::max(-kMaxRateAdjust, std::min(kMaxRateAdjust, adjust));
  return 1.0 - adjust;   // more queued than the target: make fewer samples
}

// Linear interpolation of interleaved stereo, from frames input samples to
// about frames * ratio. The phase and the last input sample carry over, so the
// output is continuous across blocks.
inline unsigned Resample(const float* in, unsigned frames, double ratio)
{
  Output& o = Out();
  const double step = 1.0 / ratio;
  const double end = double(frames - 1);
  o.resampled.resize((size_t(frames) + frames / 100 + 4) * 2);
  const size_t maxOut = o.resampled.size() / 2;
  double pos = o.resamplePhase;
  unsigned n = 0;
  while (pos < end && n < maxOut) {
    const int i = int(std::floor(pos));
    const float frac = float(pos - i);
    for (int c = 0; c < 2; ++c) {
      const float a = (i < 0) ? o.resamplePrev[c] : in[size_t(i) * 2 + c];
      const float b = in[size_t(i + 1) * 2 + c];
      o.resampled[size_t(n) * 2 + c] = a + (b - a) * frac;
    }
    ++n;
    pos += step;
  }
  o.resamplePhase = std::max(-1.0, pos - double(frames));
  o.resamplePrev[0] = in[size_t(frames - 1) * 2];
  o.resamplePrev[1] = in[size_t(frames - 1) * 2 + 1];
  return n;
}

// Queue one block of 44.1 kHz interleaved stereo (int16-scale floats).
// Returns true when the queue holds at least the target (the cores' "buffer
// full" signal, which stops the sound board thread running extra frames).
inline bool Write(const float* stereo, unsigned frames)
{
  Output& o = Out();
  if (o.device == 0 || !o.stream || !o.mutex || frames == 0)
    return true;

  const bool frameDriven = FrameDriven();
  const uint32_t target = TargetBytes();

  SDL_LockMutex(o.mutex);
  if (o.restart.exchange(false)) {
    // Start (or restart after an under-run) with exactly the target queued
    SDL_AudioStreamClear(o.stream);
    o.ringRead = o.ringWrite = 0;
    if (frameDriven)
      RingWrite(nullptr, target);
    o.rateErrorFiltered = 0.0;   // the integral is kept: it holds the clock offset
  }
  const uint32_t queued = RingUsed() + uint32_t(std::max(0, SDL_AudioStreamAvailable(o.stream)));
  SDL_UnlockMutex(o.mutex);

  const float* src = stereo;
  unsigned count = frames;
  double rate = 1.0;
  if (frameDriven) {
    rate = UpdateRateControl(queued, target);
    count = Resample(stereo, frames, rate);
    src = o.resampled.data();
  } else {
    o.resamplePhase = -1.0;
    o.resamplePrev[0] = stereo[size_t(frames - 1) * 2];
    o.resamplePrev[1] = stereo[size_t(frames - 1) * 2 + 1];
  }

  o.s16.resize(size_t(count) * 2);
  for (size_t i = 0; i < o.s16.size(); ++i) {
    const int v = int(src[i]);
    o.s16[i] = int16_t(std::max(-32768, std::min(32767, v)));
  }

  SDL_AudioStreamPut(o.stream, o.s16.data(), int(o.s16.size() * sizeof(int16_t)));
  uint8_t tmp[8192];
  for (;;) {
    const int got = SDL_AudioStreamGet(o.stream, tmp, int(sizeof(tmp)));
    if (got <= 0)
      break;
    SDL_LockMutex(o.mutex);
    RingWrite(tmp, uint32_t(got));
    SDL_UnlockMutex(o.mutex);
  }

  SDL_LockMutex(o.mutex);
  const uint32_t used = RingUsed();
  const bool full = used >= target;
  SDL_UnlockMutex(o.mutex);

  o.statsWrites++;
  o.statsFramesIn += frames;
  o.statsFramesOut += count;
  const uint64_t nowMs = SDL_GetTicks64();
  if (o.statsStartMs == 0)
    o.statsStartMs = nowMs;
  if (nowMs - o.statsStartMs >= 2000) {
    const double secs = double(nowMs - o.statsStartMs) / 1000.0;
    const double playedFrames = double(o.bytesPlayed.exchange(0)) / o.deviceFrameBytes;
    SDL_Log("AudioStats: %s writes/s=%.2f in=%.0f Hz out=%.0f Hz played=%.0f Hz (device %d) queue=%u ms rate=%.4f underruns=%u",
            frameDriven ? "frame" : "callback", o.statsWrites / secs, o.statsFramesIn / secs, o.statsFramesOut / secs,
            playedFrames / secs, o.spec.freq, unsigned(uint64_t(used) * 1000 / o.bytesPerSecond), rate, o.underRuns.exchange(0));
    o.statsStartMs = nowMs;
    o.statsWrites = 0;
    o.statsFramesIn = o.statsFramesOut = 0;
  }
  return full;
}

}  // namespace android_audio
