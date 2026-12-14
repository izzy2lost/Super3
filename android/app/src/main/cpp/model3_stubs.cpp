#include <SDL.h>
#include <vector>
#include <algorithm>

#include "android_audio_out.h"

#include "OSD/Outputs.h"
#include "OSD/Audio.h"
#include "OSD/Video.h"
#include "Types.h"
#include "Game.h"

// Minimal OSD implementations for Android/SDL.

const char* COutputs::s_outputNames[] = {
  "pause", "LampStart", "LampView1", "LampView2", "LampView3", "LampView4",
  "LampLeader", "RawDrive", "RawLamps", "BillDigit1", "BillDigit2",
  "BillDigit3", "BillDigit4", "BillDigit5",
};

COutputs::COutputs()
{
  for (int i = 0; i < NUM_OUTPUTS; i++) {
    m_first[i] = false;
    m_values[i] = 0;
  }
}

// Base class plumbing normally provided by OSD implementation.
COutputs::~COutputs() = default;

const Game& COutputs::GetGame() const { return m_game; }

const char* COutputs::GetOutputName(EOutputs /*output*/) { return "stub"; }
EOutputs COutputs::GetOutputByName(const char* /*name*/) { return OutputUnknown; }
void COutputs::SetGame(const Game& game) { m_game = game; }
UINT8 COutputs::GetValue(EOutputs output) const { return m_values[output]; }

void COutputs::SetValue(EOutputs output, UINT8 value)
{
  if (output < 0 || output >= NUM_OUTPUTS)
    return;
  UINT8 prev = m_values[output];
  m_values[output] = value;
  m_first[output] = true;
  SendOutput(output, prev, value);
}

bool COutputs::HasValue(EOutputs output)
{
  return (output >= 0 && output < NUM_OUTPUTS) ? m_first[output] : false;
}

// Provide a trivial Outputs subclass to satisfy pure virtual.
class CStubOutputs : public COutputs
{
public:
  bool Initialize() override { return true; }
  void Attached() override {}
protected:
  void SendOutput(EOutputs /*output*/, UINT8 /*prevValue*/, UINT8 /*value*/) override {}
};

// Audio: Model 3 output is mixed to stereo here and queued by the output
// shared with the Model 1/2/System 32 core (android_audio_out.h). With the
// sound board on its own thread, the audio callback paces it; single-threaded,
// audio comes once per frame and the output keeps the queue steady.
static Game::AudioTypes g_audioType = Game::AudioTypes::STEREO_LR;

void SetAudioCallback(AudioCallbackFPtr cb, void* data) { android_audio::SetWake(cb, data); }
void SetAudioEnabled(bool enabled) { android_audio::SetEnabled(enabled); }
void SetAudioType(Game::AudioTypes type) { g_audioType = type; }

bool BeginFrameVideo() { return true; }
void EndFrameVideo() {}

bool OpenAudio(const Util::Config::Node&) { return android_audio::Open(); }

bool OutputAudio(unsigned numSamples, INT16* leftFront, INT16* rightFront, INT16* leftRear, INT16* rightRear, bool flipStereo)
{
  static thread_local std::vector<float> stereo;
  stereo.resize(size_t(numSamples) * 2);
  for (unsigned i = 0; i < numSamples; ++i) {
    const int lf = leftFront ? leftFront[i] : 0;
    const int rf = rightFront ? rightFront[i] : 0;
    const int lr = leftRear ? leftRear[i] : 0;
    const int rr = rightRear ? rightRear[i] : 0;
    float l = float((lf + lr) / 2);
    float r = float((rf + rr) / 2);
    if (flipStereo) std::swap(l, r);
    stereo[size_t(i) * 2] = l;
    stereo[size_t(i) * 2 + 1] = r;
  }
  return android_audio::Write(stereo.data(), numSamples);
}

void CloseAudio() { android_audio::Close(); }
