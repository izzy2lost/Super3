// Android audio output for the Model 1/2/System 32 core (the OSD/Audio.h
// interface). The cores' float samples (int16 scale, up to 4 channels) are
// mixed to stereo here, as the desktop mixer does, and queued by the output
// shared with the Model 3 core (android_audio_out.h), which keeps the queue
// steady when audio comes once per emulated frame.

#include <SDL.h>
#include <algorithm>
#include <vector>

#include "../android_audio_out.h"
#include "OSD/Audio.h"
#include "OSD/Video.h"
#include "OSD/Logger.h"
#include "Types.h"
#include "Game.h"

static Game::AudioTypes g_audioType = Game::AudioTypes::STEREO_LR;

void SetAudioCallback(AudioCallbackFPtr cb, void* data) { android_audio::SetWake(cb, data); }
void SetAudioEnabled(bool enabled) { android_audio::SetEnabled(enabled); }
void SetAudioType(Game::AudioTypes type) { g_audioType = type; }

bool BeginFrameVideo() { return true; }
void EndFrameVideo() {}

Result OpenAudio(const Util::Config::Node&)
{
  return android_audio::Open() ? Result::OKAY : Result::FAIL;
}

bool OutputAudio(unsigned numSamples, const float* leftFront, const float* rightFront, const float* leftRear, const float* rightRear, bool flipStereo)
{
  // As the desktop mixer: these games have left and right reversed
  if (g_audioType == Game::STEREO_RL || g_audioType == Game::QUAD_1_FRL_2_RRL || g_audioType == Game::QUAD_1_RRL_2_FRL)
    flipStereo = !flipStereo;

  // Mix front and rear to stereo, as the desktop does for two host channels
  static thread_local std::vector<float> stereo;
  stereo.resize(size_t(numSamples) * 2);
  for (unsigned i = 0; i < numSamples; ++i) {
    const float lf = leftFront ? leftFront[i] : 0.0f;
    const float rf = rightFront ? rightFront[i] : 0.0f;
    const float lr = leftRear ? leftRear[i] : 0.0f;
    const float rr = rightRear ? rightRear[i] : 0.0f;
    float l = (lf + lr) * 0.5f;
    float r = (rf + rr) * 0.5f;
    if (flipStereo) std::swap(l, r);
    stereo[size_t(i) * 2] = l;
    stereo[size_t(i) * 2 + 1] = r;
  }
  return android_audio::Write(stereo.data(), numSamples);
}

void CloseAudio() { android_audio::Close(); }
