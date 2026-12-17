#include <SDL.h>
#include <SDL_main.h>
#include <SDL_system.h>
#include <jni.h>
#include <string>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>
#include <algorithm>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstring>

#include <GL/glew.h>  // compat/GL/glew.h: OpenGL ES 3.2

#include "GameLoader.h"
#include "Model1/Model1.h"
#include "Model2/Model2.h"
#include "System32/System32.h"
#include "ROMSet.h"
#include "Graphics/Render2D.h"
#include "Graphics/Model1Render.h"
#include "Graphics/System32Render.h"
#include "Graphics/IRender3D.h"
#include "Graphics/SuperAA.h"
#include "Inputs/Inputs.h"
#include "Inputs/InputSystem.h"
#include "Network/NetServer.h"
#include "OSD/Outputs.h"
#include "OSD/Audio.h"
#include "OSD/Logger.h"
#include "Sound/MPEG/MpegAudio.h"
#include "Util/NewConfig.h"
#include "Util/ConfigBuilders.h"
#include "Version.h"
#include "BlockFile.h"

#include "android_input_system.h"
#include "android_shim.h"
#include "gles_presenter.h"

// Super3's second emulator core: Sega Model 1, Model 2 and System 32, built from
// the current Supermodel sources in Cores/Supermodel. Model 3 games keep running
// on the Model 3 core (libsuper3.so, see ../model3core). This library runs in its
// own process (MultiCoreActivity), so the two never share one address space.

// Minimal OSD glue -----------------------------------------------------------

static std::string JoinPath(const std::string& a, const std::string& b);

static uint64_t g_perfCounterFrequency = 0;

// OpenGL ES 3.2 (geometry shaders, texture buffers): set on the main thread once
// the context exists, read by the loader thread.
static std::atomic<bool> g_hasGLES32{false};

static uint64_t GetDesiredRefreshRateMilliHz(const Util::Config::Node& config)
{
  float refreshRateHz = config["RefreshRate"].ValueAsDefault<float>(60.0f);
  if (refreshRateHz < 0.0f)
    refreshRateHz = -refreshRateHz;
  if (refreshRateHz < 1.0f)
    refreshRateHz = 60.0f;
  return (uint64_t)(refreshRateHz * 1000.0f + 0.5f);
}

static void SuperSleepUntil(uint64_t target)
{
  if (g_perfCounterFrequency == 0)
    g_perfCounterFrequency = SDL_GetPerformanceFrequency();
  if (g_perfCounterFrequency == 0)
    g_perfCounterFrequency = 1;

  uint64_t time = SDL_GetPerformanceCounter();

  // If we're ahead of the target, we're done.
  if (time > target)
    return;

  // Sleep for the whole number of milliseconds, then spin-wait the remainder.
  int32_t numWholeMillisToSleep = int32_t((target - time) * 1000 / g_perfCounterFrequency);
  numWholeMillisToSleep -= 1;
  if (numWholeMillisToSleep > 0)
    SDL_Delay(numWholeMillisToSleep);

  volatile uint64_t now;
  int32_t remain;
  do {
    now = SDL_GetPerformanceCounter();
    remain = int32_t(target - now);
  } while (remain > 0);
}

class StubOutputs : public COutputs {
public:
  bool Initialize() override { return true; }
  void Attached() override {}
protected:
  void SendOutput(EOutputs, UINT8, UINT8) override {}
};

// Emulator host --------------------------------------------------------------

static struct Super3Host* g_host = nullptr;

static std::string Lower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return s;
}

static bool IsStarWarsTrilogyGame(const std::string& name)
{
  const auto lower = Lower(name);
  return lower == "swtrilgy" || lower == "swtrilgya" || lower == "swtrilgyp";
}

static void GunToViewCoords(float& x, float& y)
{
  x = (x - 150.0f) / (651.0f - 150.0f);
  y = (y - 80.0f) / (465.0f - 80.0f);
}

// The visible area within the drawable, as the desktop's SetGLGeometry(): 4:3
// (496x384) centered, unless stretched.
struct ScreenLayout
{
  unsigned xOffset = 0, yOffset = 0, xRes = 0, yRes = 0, totalXRes = 0, totalYRes = 0;

  bool operator==(const ScreenLayout& o) const
  {
    return xOffset == o.xOffset && yOffset == o.yOffset && xRes == o.xRes && yRes == o.yRes &&
           totalXRes == o.totalXRes && totalYRes == o.totalYRes;
  }
  bool operator!=(const ScreenLayout& o) const { return !(*this == o); }

  static ScreenLayout For(int winW, int winH, bool keepAspect)
  {
    ScreenLayout l;
    l.totalXRes = (unsigned)std::max(winW, 1);
    l.totalYRes = (unsigned)std::max(winH, 1);
    l.xRes = l.totalXRes;
    l.yRes = l.totalYRes;
    if (keepAspect)
    {
      const float nativeAR = 496.0f / 384.0f;
      const float outAR = (float)l.totalXRes / (float)l.totalYRes;
      if (outAR > nativeAR)
        l.xRes = (unsigned)std::lround((double)l.totalYRes * nativeAR);
      else if (outAR < nativeAR)
        l.yRes = (unsigned)std::lround((double)l.totalXRes / nativeAR);
    }
    l.xOffset = (l.totalXRes - l.xRes) / 2;
    l.yOffset = (l.totalYRes - l.yRes) / 2;
    return l;
  }
};

struct Super3Host {
  // As the desktop (OSD/SDL/Main.cpp): save states of version 6, NVRAM of version 0
  static constexpr int32_t STATE_FILE_VERSION = 6;
  static constexpr int32_t NVRAM_FILE_VERSION = 0;

  Util::Config::Node config{"Global"};
  std::shared_ptr<AndroidInputSystem> inputSystem = std::make_shared<AndroidInputSystem>();
  CInputs inputs{inputSystem};
  StubOutputs outputs;
  std::shared_ptr<CNetServer> netServer;

  std::unique_ptr<GameLoader> loader;
  std::unique_ptr<IEmulator> emu;
  Game game;
  ROMSet roms;
  std::atomic<bool> ready{false};
  std::string userDataRoot;
  unsigned saveSlot = 0;
  std::atomic<int> requestSaveSlot{-1};
  std::atomic<int> requestLoadSlot{-1};
  std::atomic<int> requestMenuPause{-1}; // -1=no change, 0=resume, 1=pause
  bool menuPaused = false;
  bool threadsPausedByMenu = false;

  // Renderers: created, used and destroyed on the main (GL) thread only
  std::unique_ptr<SuperAA> superAA;
  std::unique_ptr<IRender2D> render2d;
  std::unique_ptr<IRender3D> render3d;
  ScreenLayout layout;
  int aaValue = 1;
  bool renderersAttached = false;

  Super3Host() { BuildBaseConfig(); }


  void SetUserDataRoot(std::string root)
  {
    userDataRoot = std::move(root);
    if (userDataRoot.empty())
      return;
    try {
      std::filesystem::create_directories(userDataRoot);
      std::filesystem::create_directories(JoinPath(userDataRoot, "Saves"));
      std::filesystem::create_directories(JoinPath(userDataRoot, "NVRAM"));
      std::filesystem::current_path(userDataRoot);
      SDL_Log("User data root: %s", userDataRoot.c_str());
    } catch (...) {
      // Ignore any path errors; caller can still override with absolute paths.
    }
  }

  std::string DataRoot() const { return userDataRoot.empty() ? std::string("super3-multicore") : userDataRoot; }

  std::string NvramPathForGame() const
  {
    return JoinPath(JoinPath(DataRoot(), "NVRAM"), game.name + ".nv");
  }

  void LoadNVRAMIfPresent()
  {
    const std::string filePath = NvramPathForGame();
    if (!std::filesystem::exists(filePath) || !emu)
      return;

    CBlockFile nv;
    if (Result::OKAY != nv.Load(filePath))
      return;
    if (Result::OKAY != nv.FindBlock("Supermodel NVRAM State"))
      return;

    int32_t fileVersion = -1;
    nv.Read(&fileVersion, sizeof(fileVersion));
    if (fileVersion != NVRAM_FILE_VERSION)
      return;

    emu->LoadNVRAM(&nv);
    nv.Close();
    SDL_Log("Loaded NVRAM: %s", filePath.c_str());
  }

  void SaveNVRAM()
  {
    if (!emu || game.name.empty())
      return;

    const std::string filePath = NvramPathForGame();
    try {
      std::filesystem::create_directories(std::filesystem::path(filePath).parent_path());
    } catch (...) {
      // ignore
    }

    CBlockFile nv;
    if (Result::OKAY != nv.Create(filePath, "Supermodel NVRAM State", "Supermodel Version " + SupermodelVersion()))
      return;

    int32_t fileVersion = NVRAM_FILE_VERSION;
    nv.Write(&fileVersion, sizeof(fileVersion));
    nv.Write(game.name);
    emu->SaveNVRAM(&nv);
    nv.Close();
    SDL_Log("Saved NVRAM: %s", filePath.c_str());
  }

  // Upstream's defaults, with the Android port's own preferences over them.
  // Supermodel.ini (global, then the game's section) is merged over this.
  void BuildBaseConfig()
  {
    config = AndroidDefaultConfig();

    // Enable the core's sound-board thread so audio can stay smooth even if
    // rendering/input causes occasional stalls on Android.
    config.Set("MultiThreaded", true);
    config.Set("GPUMultiThreaded", false);
    config.Set("EmulateSound", true);
    config.Set("EmulateDSB", true);
    config.Set("Balance", 0.0f);
    config.Set("BalanceLeftRight", 0.0f);
    config.Set("BalanceFrontRear", 0.0f);
    config.Set("SoundVolume", 100);
    config.Set("MusicVolume", 150);
    config.Set("New3DEngine", true);
    config.Set("QuadRendering", false);
    config.Set("FlipStereo", false);
    config.Set("PowerPCFrequency", 50u);
    config.Set("ForceFeedback", false);
    config.Set("Network", false);
    config.Set("SimulateNet", true);
    config.Set("PortIn", 1970u);
    config.Set("PortOut", 1971u);
    config.Set("AddressOut", std::string("127.0.0.1"));
    config.Set("Throttle", true);
    config.Set("RefreshRate", 60.0f);
    config.Set("Crosshairs", 0);
    config.Set("UpscaleMode", 2);   // bilinear
    config.Set("Supersampling", 1);

    // Lightgun games: reload immediately when tapping the off-screen button.
    config.Set("InputAutoTrigger", std::string("1"));
    config.Set("InputAutoTrigger2", std::string("1"));

    // Default keyboard bindings. On Android, our input system synthesizes these
    // via touch/controller.
    config.Set("InputCoin1", std::string("KEY_5"));
    config.Set("InputStart1", std::string("KEY_1"));
    config.Set("InputServiceA", std::string("KEY_F1"));
    config.Set("InputTestA", std::string("KEY_F2"));
    config.Set("InputJoyUp", std::string("KEY_UP"));
    config.Set("InputJoyDown", std::string("KEY_DOWN"));
    config.Set("InputJoyLeft", std::string("KEY_LEFT"));
    config.Set("InputJoyRight", std::string("KEY_RIGHT"));
    config.Set("InputSteeringLeft", std::string("KEY_LEFT"));
    config.Set("InputSteeringRight", std::string("KEY_RIGHT"));
    config.Set("InputAccelerator", std::string("KEY_W"));
    config.Set("InputBrake", std::string("KEY_S"));
    config.Set("UISaveState", std::string("KEY_F5"));
    config.Set("UIChangeSlot", std::string("KEY_F6"));
    config.Set("UILoadState", std::string("KEY_F7"));
    config.Set("InputUISelectCrosshairs", std::string("KEY_F8"));
  }

  // Adds the key to an input's mapping (its Supermodel.ini value, or the core's
  // default when the .ini doesn't set it)
  void AddKeyToInput(const char* input, const char* keyToken, const char* coreDefault)
  {
    std::string v = config[input].ValueAsDefault<std::string>(coreDefault);
    if (v.find(keyToken) != std::string::npos)
      return;
    if (v.empty() || Lower(v) == "none")
      config.Set(input, std::string(keyToken));
    else
      config.Set(input, std::string(keyToken) + "," + v);
  }

  void ApplyGameHardOverrides(const std::string& gameName)
  {
    // Model 1 flight games (no driving controls): the touch overlay's pedals
    // and view button send the accelerator/brake and VR1-4 keys. Those become
    // keys nothing else uses, added to the throttle and view inputs (the
    // games' own defaults, Src/Inputs/Inputs.cpp, overlap the usual ones).
    if (game.inputs & Game::INPUT_THROTTLE) {
      config.Set("InputAccelerator", std::string("KEY_HOME"));
      config.Set("InputBrake", std::string("KEY_END"));
      AddKeyToInput("InputThrottleUp", "KEY_HOME", "KEY_X");
      AddKeyToInput("InputThrottleDown", "KEY_END", "KEY_Z");
    }
    if (game.inputs & Game::INPUT_FLIGHT_VIEW4) {
      static const char* const viewKeys[4] = { "KEY_INSERT", "KEY_DELETE", "KEY_PAGEUP", "KEY_PAGEDOWN" };
      static const char* const viewDefaults[4] = { "KEY_Q", "KEY_W", "KEY_E", "KEY_R" };
      for (int i = 0; i < 4; i++) {
        const std::string n = std::to_string(i + 1);
        config.Set("InputVR" + n, std::string(viewKeys[i]));
        AddKeyToInput(("InputFlightView" + n).c_str(), viewKeys[i], viewDefaults[i]);
      }
    }

    if (IsStarWarsTrilogyGame(gameName)) {
      // Star Wars Trilogy touch/mousepad aim should match finger direction.
      config.Set("InputAnalogJoyX", std::string("JOY_XAXIS,MOUSE_XAXIS"));
      config.Set("InputAnalogJoyY", std::string("JOY_YAXIS,MOUSE_YAXIS"));
    }
  }

  void ApplyPlatformOverrides()
  {
    if (game.platform == Game::PLATFORM_SYSTEM32) {
      // The System 32 GPU renderer draws shadow sprites with a logical AND,
      // which OpenGL ES doesn't have (compat/GL/glew.h): draw with the CPU
      config.Set("System32SoftwareRender", true);
    } else if (game.platform == Game::PLATFORM_MODEL2 && !g_hasGLES32.load()) {
      // The Model 2 GPU renderer reads the board's memory through texture
      // buffers (OpenGL ES 3.2): without them, draw with the CPU
      config.Set("Model2SoftwareRender", true);
      SDL_Log("OpenGL ES 3.2 not available: Model 2 uses the software renderer");
    }
  }

  void ApplyAndroidHardOverrides()
  {
    auto ensureKeyboardFallback = [&](const char* cfgKey, const char* defaultKeyToken) {
      std::string v = config[cfgKey].ValueAsDefault<std::string>("");
      if (v.empty()) {
        config.Set(cfgKey, std::string(defaultKeyToken));
        return;
      }
      std::string upper = v;
      std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return (char)std::toupper(c); });
      if (upper.find("KEY_") == std::string::npos) {
        config.Set(cfgKey, std::string(defaultKeyToken) + "," + v);
      }
    };

    // Settings that must remain stable on Android (unsupported or not yet wired).
    config.Set("InputSystem", std::string("sdl"));
    config.Set("Outputs", std::string("none"));
    config.Set("ForceFeedback", false);
    config.Set("New3DEngine", true);   // the legacy renderer is desktop OpenGL only

    // Ensure netboard keys exist and values are sane.
    {
      bool networkEnabled = config["Network"].ValueAsDefault<bool>(false);
      bool simulateNet = config["SimulateNet"].ValueAsDefault<bool>(true);

      unsigned portIn = 1970;
      unsigned portOut = 1971;
      try { portIn = config["PortIn"].ValueAsDefault<unsigned>(1970); } catch (...) { portIn = 1970; }
      try { portOut = config["PortOut"].ValueAsDefault<unsigned>(1971); } catch (...) { portOut = 1971; }
      if (portIn == 0 || portIn > 65535) portIn = 1970;
      if (portOut == 0 || portOut > 65535) portOut = 1971;

      std::string addressOut = config["AddressOut"].ValueAsDefault<std::string>("127.0.0.1");
      if (addressOut.size() >= 2 && addressOut.front() == '"' && addressOut.back() == '"')
        addressOut = addressOut.substr(1, addressOut.size() - 2);
      if (addressOut.empty())
        addressOut = "127.0.0.1";

      config.Set("Network", networkEnabled);
      config.Set("SimulateNet", simulateNet);
      config.Set("PortIn", portIn);
      config.Set("PortOut", portOut);
      config.Set("AddressOut", addressOut);

      // Full netboard emulation remains thread-sensitive. Keep the Android
      // default (simulated netboard) for easier, stable online setup.
      if (networkEnabled && !simulateNet) {
        config.Set("MultiThreaded", false);
        config.Set("GPUMultiThreaded", false);
      }
    }

    // Ensure touch zones always have a working keyboard mapping even if the user remaps to joystick-only.
    ensureKeyboardFallback("InputCoin1", "KEY_5");
    ensureKeyboardFallback("InputStart1", "KEY_1");
    ensureKeyboardFallback("InputServiceA", "KEY_F1");
    ensureKeyboardFallback("InputTestA", "KEY_F2");
    ensureKeyboardFallback("InputJoyUp", "KEY_UP");
    ensureKeyboardFallback("InputJoyDown", "KEY_DOWN");
    ensureKeyboardFallback("InputJoyLeft", "KEY_LEFT");
    ensureKeyboardFallback("InputJoyRight", "KEY_RIGHT");
    ensureKeyboardFallback("InputSteeringLeft", "KEY_LEFT");
    ensureKeyboardFallback("InputSteeringRight", "KEY_RIGHT");
    ensureKeyboardFallback("InputAccelerator", "KEY_W");
    ensureKeyboardFallback("InputBrake", "KEY_S");
    ensureKeyboardFallback("InputPunch", "KEY_A");
    ensureKeyboardFallback("InputKick", "KEY_S");
    ensureKeyboardFallback("InputGuard", "KEY_D");
    ensureKeyboardFallback("InputEscape", "KEY_F");
    ensureKeyboardFallback("InputShift", "KEY_A");
    ensureKeyboardFallback("InputBeat", "KEY_S");
    ensureKeyboardFallback("InputCharge", "KEY_D");
    ensureKeyboardFallback("InputJump", "KEY_F");

    // Racing view buttons.
    ensureKeyboardFallback("InputViewChange", "KEY_A");
    ensureKeyboardFallback("InputVR1", "KEY_A");
    ensureKeyboardFallback("InputVR2", "KEY_S");
    ensureKeyboardFallback("InputVR3", "KEY_D");
    ensureKeyboardFallback("InputVR4", "KEY_F");

    // Virtual-On (twin joystick) macros/buttons: keep keyboard fallbacks so touch controls work even
    // if the user remaps to joystick-only.
    ensureKeyboardFallback("InputTwinJoyTurnLeft", "KEY_Q");
    ensureKeyboardFallback("InputTwinJoyTurnRight", "KEY_W");
    ensureKeyboardFallback("InputTwinJoyForward", "KEY_UP");
    ensureKeyboardFallback("InputTwinJoyReverse", "KEY_DOWN");
    ensureKeyboardFallback("InputTwinJoyStrafeLeft", "KEY_LEFT");
    ensureKeyboardFallback("InputTwinJoyStrafeRight", "KEY_RIGHT");
    ensureKeyboardFallback("InputTwinJoyJump", "KEY_E");
    ensureKeyboardFallback("InputTwinJoyCrouch", "KEY_R");
    ensureKeyboardFallback("InputTwinJoyShot1", "KEY_A");
    ensureKeyboardFallback("InputTwinJoyShot2", "KEY_S");
    ensureKeyboardFallback("InputTwinJoyTurbo1", "KEY_Z");
    ensureKeyboardFallback("InputTwinJoyTurbo2", "KEY_X");
    ensureKeyboardFallback("InputUISelectCrosshairs", "KEY_F8");
  }

  // Defaults, then Supermodel.ini's global section, then the game's section,
  // then what Android must keep fixed.
  void BuildConfig(const std::string& gameSectionName)
  {
    BuildBaseConfig();

    // Android's default bindings (Config/InputDefaults.ini, from the APK:
    // Supermodel's desktop defaults number controller buttons differently),
    // global then the game's section
    const std::string defaultsPath = JoinPath(JoinPath(DataRoot(), "Config"), "InputDefaults.ini");
    if (std::filesystem::exists(defaultsPath)) {
      Util::Config::Node defaults{"Global"};
      if (Util::Config::FromINIFile(&defaults, defaultsPath)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Failed to parse %s", defaultsPath.c_str());
      } else {
        {
          Util::Config::Node merged{"Global"};
          Util::Config::MergeINISections(&merged, config, defaults);
          config = merged;
        }
        if (!gameSectionName.empty()) {
          if (const Util::Config::Node* section = defaults.TryGet(gameSectionName)) {
            Util::Config::Node merged{"Global"};
            Util::Config::MergeINISections(&merged, config, *section);
            config = merged;
          }
        }
      }
    }

    const std::string iniPath = JoinPath(JoinPath(DataRoot(), "Config"), "Supermodel.ini");
    if (!std::filesystem::exists(iniPath)) {
      SDL_Log("Supermodel.ini not found at %s (using built-in defaults)", iniPath.c_str());
    } else {
      Util::Config::Node iniConfig{"Global"};
      if (Util::Config::FromINIFile(&iniConfig, iniPath)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Failed to parse %s (using built-in defaults)", iniPath.c_str());
      } else {
        {
          Util::Config::Node merged{"Global"};
          Util::Config::MergeINISections(&merged, config, iniConfig);
          config = merged;
        }
        if (!gameSectionName.empty()) {
          const Util::Config::Node* section = iniConfig.TryGet(gameSectionName);
          if (section != nullptr) {
            Util::Config::Node merged{"Global"};
            Util::Config::MergeINISections(&merged, config, *section);
            config = merged;
          }
        }
      }
    }

    ApplyAndroidHardOverrides();
    inputSystem->ApplyConfig(config);
  }

  bool InitLoader(const std::string& gamesXml) {
    BuildConfig(std::string());
    if (!std::filesystem::exists(gamesXml)) {
      ErrorLog("Games XML not found at %s", gamesXml.c_str());
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Games XML not found at %s", gamesXml.c_str());
      return false;
    }
    // ROM patch overlays (<game>.xml) live in Config/Overlays, as on the desktop
    const std::string overlayDir = JoinPath(JoinPath(DataRoot(), "Config"), "Overlays");
    loader = std::make_unique<GameLoader>(gamesXml, std::filesystem::is_directory(overlayDir) ? overlayDir : std::string());
    return true;
  }

  // Loader thread: everything up to (not including) the renderers, which
  // need the GL context of the main thread (see AttachRenderers()).
  bool LoadGameFromZip(const std::string& zipPath, const std::string& gameName) {
    try {
      SDL_Log("LoadGameFromZip: zip=%s game=%s", zipPath.c_str(), gameName.empty() ? "<auto>" : gameName.c_str());

      if (!loader) return false;
      if (!std::filesystem::exists(zipPath)) {
        ErrorLog("ROM zip missing: %s", zipPath.c_str());
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "ROM zip missing: %s", zipPath.c_str());
        return false;
      }

      // The loader picks the set the zip is named after (the app stages each
      // zip as <set>.zip), with its parent's zip from the same folder
      SDL_Log("Loading ROM definitions...");
      if (loader->Load(&game, &roms, zipPath, std::string())) {
        ErrorLog("Failed to load ROM definition for %s", zipPath.c_str());
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Failed to load ROM definition for %s", zipPath.c_str());
        return false;
      }
      SDL_Log("Game: %s (%s, %s)", game.name.c_str(), game.title.c_str(), Game::SteppingName(game.stepping));
      if (!gameName.empty() && Lower(gameName) != game.name)
        SDL_Log("Note: asked for '%s', the zip holds '%s'", gameName.c_str(), game.name.c_str());

      const bool gunGame =
        (game.inputs & (Game::INPUT_GUN1 | Game::INPUT_GUN2 | Game::INPUT_ANALOG_GUN1 | Game::INPUT_ANALOG_GUN2)) != 0;
      const bool analogJoystickGame = (game.inputs & (Game::INPUT_ANALOG_JOYSTICK | Game::INPUT_ANALOG_JOYSTICK2)) != 0;
      inputSystem->SetGunTouchEnabled(gunGame || analogJoystickGame);
      // The controller's stick moves a gun's sight like a cursor; in flight and
      // stick games (Wing War, Star Wars Arcade, Sky Target...) it stays a
      // stick that springs back to the centre
      inputSystem->SetGunStickAimEnabled(gunGame);

      const bool analogGunGame = (game.inputs & (Game::INPUT_ANALOG_GUN1 | Game::INPUT_ANALOG_GUN2)) != 0;
      inputSystem->SetVirtualAnalogGunEnabled(analogGunGame);

      const bool vehicleGame = (game.inputs & (Game::INPUT_VEHICLE | Game::INPUT_HARLEY)) != 0;
      inputSystem->SetVirtualWheelEnabled(vehicleGame);

      inputSystem->SetVirtualAnalogJoystickEnabled(analogJoystickGame);

      const bool shift4 = (game.inputs & Game::INPUT_SHIFT4) != 0;
      const bool shiftUpDown = (game.inputs & Game::INPUT_SHIFTUPDOWN) != 0;
      inputSystem->SetVirtualShifterMode(shift4, shiftUpDown);

      // Supermodel.ini overrides (Global + [ game ]) now that the loader has determined game.name.
      BuildConfig(game.name);
      ApplyGameHardOverrides(game.name);
      ApplyPlatformOverrides();
      inputSystem->ApplyConfig(config);
      if (config["Network"].ValueAsDefault<bool>(false)) {
        const bool simulate = config["SimulateNet"].ValueAsDefault<bool>(true);
        const unsigned portIn = config["PortIn"].ValueAsDefault<unsigned>(1970);
        const unsigned portOut = config["PortOut"].ValueAsDefault<unsigned>(1971);
        const std::string addressOut = config["AddressOut"].ValueAsDefault<std::string>("127.0.0.1");
        SDL_Log("NetBoard enabled (%s): PortIn=%u PortOut=%u AddressOut=%s",
                simulate ? "simulated" : "emulated",
                portIn,
                portOut,
                addressOut.c_str());
      } else {
        SDL_Log("NetBoard disabled.");
      }

      // Initialize inputs before attaching to model
      if (!inputs.Initialize()) {
        ErrorLog("Inputs initialization failed");
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Inputs initialization failed");
        return false;
      }
      inputs.LoadFromConfig(config);

      // Network server (net board): if it can't listen, emulation continues
      if (game.netboard_present && config["Network"].ValueAsDefault<bool>(false)) {
        netServer = std::make_shared<CNetServer>(config["PortIn"].ValueAs<unsigned>(), "Supermodel " + SupermodelVersion() + " (" + game.name + ")");
        netServer->Start();
      }

      // The emulator for the game's platform
      switch (game.platform) {
      case Game::PLATFORM_MODEL1:
        emu = std::make_unique<CModel1>(config, &inputs, &outputs, netServer);
        break;
      case Game::PLATFORM_MODEL2:
        emu = std::make_unique<CModel2>(config, &inputs, &outputs, netServer);
        break;
      case Game::PLATFORM_SYSTEM32:
        emu = std::make_unique<CSystem32>(config, &inputs, &outputs, netServer);
        break;
      default:
        // Model 3 runs on the Model 3 core; the PRO-1000 is not a game platform
        ErrorLog("%s: this core runs Model 1, Model 2 and System 32 games only.", game.name.c_str());
        return false;
      }

      SDL_Log("Emulator Init...");
      if (Result::OKAY != emu->Init(game, roms)) {
        ErrorLog("Emulator Init failed");
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Emulator Init failed");
        emu.reset();
        return false;
      }
      roms = ROMSet();  // free up this memory we won't need anymore

      // Customized music for games with MPEG boards
      MpegDec::LoadCustomTracks(JoinPath(JoinPath(DataRoot(), "Config"), "Music.xml"), game);

      // Persisted test menu settings (e.g., Daytona 2 Link ID = SINGLE).
      LoadNVRAMIfPresent();

      SDL_Log("LoadGameFromZip complete.");
      return true;
    } catch (const std::exception& ex) {
      ErrorLog("Exception during LoadGameFromZip: %s", ex.what());
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Exception during LoadGameFromZip: %s", ex.what());
      ready.store(false, std::memory_order_release);
      emu.reset();
      return false;
    }
  }

  // Main thread. The renderer the emulator draws through, as the desktop's
  // CreateRender2D(): the Model 1 renderer (tilemaps and 3D) for Model 1 and 2,
  // the System 32 one for System 32. None of them has a separate 3D renderer.
  std::unique_ptr<IRender2D> CreateRender2D()
  {
    if (game.platform == Game::PLATFORM_SYSTEM32)
      return std::make_unique<CSystem32Render>();
    return std::make_unique<CModel1Render>();
  }

  // Main thread: (re)creates the renderers for the drawable's size and
  // attaches them, as the desktop does when the window is resized. Emulator
  // threads are paused while the renderers change.
  bool AttachRenderers(int winW, int winH)
  {
    if (!emu)
      return false;

    const bool keepAspect = !config["Stretch"].ValueAsDefault<bool>(false);
    const ScreenLayout newLayout = ScreenLayout::For(winW, winH, keepAspect);
    if (renderersAttached && newLayout == layout)
      return true;

    const bool firstTime = !renderersAttached;
    const bool pauseHere = !firstTime && !threadsPausedByMenu;
    if (pauseHere)
      emu->PauseThreads();

    layout = newLayout;
    if (inputSystem)
      inputSystem->SetTouchGameArea((float)layout.xOffset / (float)layout.totalXRes,
                                    (float)layout.yOffset / (float)layout.totalYRes,
                                    (float)layout.xRes / (float)layout.totalXRes,
                                    (float)layout.yRes / (float)layout.totalYRes);
    SDL_Log("Renderers for %ux%u (viewable %ux%u at %u,%u)", layout.totalXRes, layout.totalYRes,
            layout.xRes, layout.yRes, layout.xOffset, layout.yOffset);

    if (!superAA) {
      aaValue = std::clamp(config["Supersampling"].ValueAsDefault<int>(1), 1, 4);
      const int crt = std::clamp(config["CRTcolors"].ValueAsDefault<int>(0), 0, 5);
      superAA = std::make_unique<SuperAA>(aaValue, (CRTcolor)crt);
    }
    superAA->Init(layout.totalXRes, layout.totalYRes);

    render2d.reset();
    render2d = CreateRender2D();
    const auto upscale = (UpscaleMode)std::clamp(config["UpscaleMode"].ValueAsDefault<int>(2), 0, 3);
    const unsigned aa = (unsigned)aaValue;
    if (Result::OKAY != render2d->Init(layout.xOffset * aa, layout.yOffset * aa, layout.xRes * aa, layout.yRes * aa,
                                       layout.totalXRes * aa, layout.totalYRes * aa, superAA->GetTargetID(), upscale)) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "2D renderer Init failed");
      if (pauseHere)
        emu->ResumeThreads();
      return false;
    }

    emu->AttachRenderers(render2d.get(), render3d.get(), superAA.get());
    renderersAttached = true;

    if (firstTime) {
      // Establish initial CPU/device state, as the desktop: after the renderers are attached
      SDL_Log("Emulator Reset...");
      emu->Reset();
      ready.store(true, std::memory_order_release);
    } else if (pauseHere) {
      emu->ResumeThreads();
    }
    return true;
  }

  void DestroyRenderers()
  {
    render2d.reset();
    render3d.reset();
    superAA.reset();
    renderersAttached = false;
  }

  void ApplyMenuPaused(bool paused)
  {
    menuPaused = paused;
    if (!emu)
      return;

    if (paused) {
      if (!threadsPausedByMenu) {
        SDL_Log("Menu pause ON");
        emu->PauseThreads();
        SetAudioEnabled(false);
        threadsPausedByMenu = true;
      }
    } else {
      if (threadsPausedByMenu) {
        SDL_Log("Menu pause OFF");
        emu->ResumeThreads();
        SetAudioEnabled(true);
        threadsPausedByMenu = false;
      }
    }
  }

  void RunFrame() {
    if (!ready.load(std::memory_order_acquire) || !emu)
      return;

    // Controller connected/disconnected: rebuild joystick sources and re-parse the JOY mappings.
    if (inputSystem->TakeControllersChanged()) {
      inputSystem->ApplyControllerHotplug();
      inputs.LoadFromConfig(config);
    }

    const int pauseReq = requestMenuPause.exchange(-1, std::memory_order_acq_rel);
    if (pauseReq != -1) {
      ApplyMenuPaused(pauseReq == 1);
    }

    const int saveReq = requestSaveSlot.exchange(-1, std::memory_order_acq_rel);
    if (saveReq >= 0) {
      saveSlot = static_cast<unsigned>(saveReq) % 10u;
      SDL_Log("UI save state requested (slot %u)", saveSlot);
      WithThreadsPaused([&] { SaveState(); });
    }

    const int loadReq = requestLoadSlot.exchange(-1, std::memory_order_acq_rel);
    if (loadReq >= 0) {
      saveSlot = static_cast<unsigned>(loadReq) % 10u;
      SDL_Log("UI load state requested (slot %u)", saveSlot);
      WithThreadsPaused([&] { LoadState(); });
    }

    // Poll inputs once per frame (matches desktop OSD flow). The Android input
    // system reports touch/lightgun positions in a fixed 496x384 space (see
    // AndroidInputSystem::SetMousePosFromNormalized()), so that's the geometry.
    inputs.Poll(&game, 0, 0, 496, 384);

    if (inputs.uiSelectCrosshairs && inputs.uiSelectCrosshairs->Pressed())
    {
      if (HasGunInputs())
      {
        int crosshairs = config["Crosshairs"].ValueAsDefault<int>(0);
        crosshairs = (crosshairs + 1) & 3;
        config.Set("Crosshairs", crosshairs);
      }
    }

    // If a physical keyboard is attached, allow the canonical hotkeys too.
    if (!threadsPausedByMenu) {
      if (inputs.uiSaveState && inputs.uiSaveState->Pressed()) {
        requestSaveSlot.store(static_cast<int>(saveSlot), std::memory_order_release);
      } else if (inputs.uiChangeSlot && inputs.uiChangeSlot->Pressed()) {
        saveSlot = (saveSlot + 1) % 10;
        SDL_Log("Save slot: %u", saveSlot);
      } else if (inputs.uiLoadState && inputs.uiLoadState->Pressed()) {
        requestLoadSlot.store(static_cast<int>(saveSlot), std::memory_order_release);
      }
    }

    if (threadsPausedByMenu) emu->RenderFrame();
    else emu->RunFrame();
  }

  template <typename F>
  void WithThreadsPaused(F&& fn)
  {
    const bool wasPaused = threadsPausedByMenu;
    if (!wasPaused) {
      emu->PauseThreads();
      SetAudioEnabled(false);
    }
    fn();
    if (!wasPaused) {
      emu->ResumeThreads();
      SetAudioEnabled(true);
    }
  }

  bool HasGunInputs() const
  {
    return (game.inputs & (Game::INPUT_GUN1 | Game::INPUT_GUN2 | Game::INPUT_ANALOG_GUN1 | Game::INPUT_ANALOG_GUN2)) != 0 ||
           game.name == "lostwsga";
  }

  std::string SaveStatePath() const
  {
    return JoinPath(JoinPath(DataRoot(), "Saves"), game.name + ".st" + std::to_string(saveSlot));
  }

  void SaveState()
  {
    if (!emu || game.name.empty())
      return;
    if (!emu->SupportsSaveStates()) {
      SDL_Log("Save states are not supported for this system.");
      return;
    }

    const std::string filePath = SaveStatePath();
    try {
      std::filesystem::create_directories(std::filesystem::path(filePath).parent_path());
    } catch (...) {
      // ignore
    }

    CBlockFile state;
    if (Result::OKAY != state.Create(filePath, "Supermodel Save State", "Supermodel Version " + SupermodelVersion()))
    {
      ErrorLog("Unable to save state to '%s'.", filePath.c_str());
      return;
    }

    int32_t fileVersion = STATE_FILE_VERSION;
    state.Write(&fileVersion, sizeof(fileVersion));
    state.Write(game.name);
    emu->SaveState(&state);
    state.Close();
    SDL_Log("Saved state to '%s'.", filePath.c_str());
  }

  void LoadState()
  {
    if (!emu || game.name.empty())
      return;
    if (!emu->SupportsSaveStates()) {
      SDL_Log("Save states are not supported for this system.");
      return;
    }

    const std::string filePath = SaveStatePath();
    CBlockFile state;
    if (Result::OKAY != state.Load(filePath))
    {
      ErrorLog("Unable to load state from '%s'.", filePath.c_str());
      return;
    }

    if (Result::OKAY != state.FindBlock("Supermodel Save State"))
    {
      ErrorLog("'%s' does not appear to be a valid save state file.", filePath.c_str());
      return;
    }

    int32_t fileVersion;
    state.Read(&fileVersion, sizeof(fileVersion));
    if (fileVersion != STATE_FILE_VERSION)
    {
      ErrorLog("'%s' is incompatible with this version of Supermodel.", filePath.c_str());
      return;
    }

    emu->LoadState(&state);
    state.Close();
    SDL_Log("Loaded state from '%s'.", filePath.c_str());
  }
};

static std::string JoinPath(const std::string& a, const std::string& b)
{
  if (a.empty()) return b;
  if (b.empty()) return a;
  if (a.back() == '/' || a.back() == '\\') return a + b;
  return a + "/" + b;
}

static std::optional<std::string> FindFirstExisting(const std::vector<std::string>& candidates)
{
  for (const auto& p : candidates) {
    if (!p.empty() && std::filesystem::exists(p)) {
      return p;
    }
  }
  return std::nullopt;
}

static void RenderCrosshairsIfNeeded(Super3Host& host, GlesPresenter& presenter)
{
  if (!host.emu)
    return;

  const unsigned crosshairs = (unsigned)host.config["Crosshairs"].ValueAsDefault<int>(0) & 3u;
  if (crosshairs == 0 || !host.HasGunInputs())
    return;

  const uint32_t inputs = host.game.inputs;
  float x[2] = {0.0f, 0.0f};
  float y[2] = {0.0f, 0.0f};
  bool offscreen[2] = {false, false};
  bool have[2] = {false, false};

  for (int p = 0; p < 2; p++)
  {
    const uint32_t analogFlag = p == 0 ? Game::INPUT_ANALOG_GUN1 : Game::INPUT_ANALOG_GUN2;
    const uint32_t gunFlag = p == 0 ? Game::INPUT_GUN1 : Game::INPUT_GUN2;
    if (inputs & analogFlag)
    {
      x[p] = host.inputs.analogGunX[p]->value / 255.0f;
      y[p] = (255.0f - host.inputs.analogGunY[p]->value) / 255.0f;
      offscreen[p] = host.inputs.analogTriggerLeft[p]->value || host.inputs.analogTriggerRight[p]->value;
      have[p] = true;
    }
    else if (inputs & gunFlag)
    {
      x[p] = (float)host.inputs.gunX[p]->value;
      y[p] = (float)host.inputs.gunY[p]->value;
      GunToViewCoords(x[p], y[p]);
      offscreen[p] = host.inputs.trigger[p]->offscreenValue > 0;
      have[p] = true;
    }
  }

  const ScreenLayout& l = host.layout;
  const float aspect = (l.yRes > 0) ? (float)l.xRes / (float)l.yRes : 1.0f;
  static const float colors[2][3] = { {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f} };
  for (int p = 0; p < 2; p++)
  {
    if ((crosshairs & (1u << p)) && have[p] && !offscreen[p])
    {
      presenter.RenderCrosshair(std::clamp(x[p], 0.0f, 1.0f), std::clamp(y[p], 0.0f, 1.0f),
                                colors[p][0], colors[p][1], colors[p][2], aspect,
                                (int)l.xOffset, (int)l.yOffset, (int)l.xRes, (int)l.yRes);
    }
  }
}

// Creates the window and an OpenGL ES context: 3.2 if the device has it (the
// Model 2 GPU renderer needs it), else 3.0.
static bool CreateWindowAndContext(SDL_Window*& window, SDL_GLContext& gl)
{
  struct GlConfig {
    int minor;
    int depth;
    int stencil;
  };
  const GlConfig configs[] = {
    {2, 24, 8},
    {2, 24, 0},
    {0, 24, 8},
    {0, 24, 0},
    {0, 16, 8},
    {0, 16, 0},
  };

  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

  window = nullptr;
  gl = nullptr;
  for (const auto& cfg : configs) {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, cfg.minor);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, cfg.depth);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, cfg.stencil);

    window = SDL_CreateWindow(
      "Super3 (Model 1/2, System 32)",
      SDL_WINDOWPOS_CENTERED,
      SDL_WINDOWPOS_CENTERED,
      1280,
      720,
      SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL
    );

    if (!window) {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_CreateWindow failed: %s", SDL_GetError());
      return false;
    }

    gl = SDL_GL_CreateContext(window);
    if (gl) {
      SDL_Log("SDL GL context created (ES 3.%d, depth=%d, stencil=%d)", cfg.minor, cfg.depth, cfg.stencil);
      return true;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_GL_CreateContext failed (ES 3.%d depth=%d stencil=%d): %s",
                 cfg.minor, cfg.depth, cfg.stencil, SDL_GetError());
    SDL_DestroyWindow(window);
    window = nullptr;
  }
  return false;
}

extern "C" int SDL_main(int argc, char* argv[]) {
  InstallAndroidLogger(false);

  // Encourage landscape on Android; otherwise SDL may default to a "user"
  // orientation that respects rotation lock.
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  // Let Android's own input stack drive Xbox-protocol pads (GameSir, 8BitDo, PowerA, ...).
  // SDL's HIDAPI Xbox driver needs a USB permission grant plus an init handshake that
  // some third-party pads never complete, which leaves the controller silent in-game.
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "0");
  // Prevent the device from dimming/sleeping while the emulator is running.
  SDL_DisableScreenSaver();

  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_Init failed: %s", SDL_GetError());
    return 1;
  }

  SDL_Window* window = nullptr;
  SDL_GLContext gl = nullptr;
  if (!CreateWindowAndContext(window, gl)) {
    SDL_Quit();
    return 1;
  }

  SDL_GL_MakeCurrent(window, gl);
  SDL_GL_SetSwapInterval(1);

  SDL_Log("GL_VENDOR=%s", reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
  SDL_Log("GL_RENDERER=%s", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
  SDL_Log("GL_VERSION=%s", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
  SDL_Log("GLSL_VERSION=%s", reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)));
  g_hasGLES32.store(Super3_HasGLES32() != 0);
  SDL_Log("OpenGL ES 3.2: %s", g_hasGLES32.load() ? "yes" : "no");

  GlesPresenter presenter;
  if (!presenter.Init()) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "GlesPresenter.Init failed");
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 1;
  }

  Super3Host host;
  g_host = &host;

  // Locate resources. Prefer app-specific external storage (no runtime perms),
  // but also probe common legacy locations for dev convenience.
  const char* external = SDL_AndroidGetExternalStoragePath();
  const char* internal = SDL_AndroidGetInternalStoragePath();

  std::vector<std::string> roots;
  if (external) roots.emplace_back(external);
  if (internal) roots.emplace_back(internal);
  roots.emplace_back("/storage/emulated/0");
  roots.emplace_back("/sdcard");

  // Where we store runtime data (NVRAM, etc.). Prefer app-specific external storage.
  std::string preferredDataRoot;
  if (external) preferredDataRoot = JoinPath(JoinPath(external, "super3"), "multicore");
  else if (internal) preferredDataRoot = JoinPath(JoinPath(internal, "super3"), "multicore");
  else preferredDataRoot = "/storage/emulated/0/super3/multicore";
  host.SetUserDataRoot(preferredDataRoot);

  std::vector<std::string> gamesCandidates;
  std::vector<std::string> romCandidates;
  for (const auto& r : roots) {
    gamesCandidates.emplace_back(JoinPath(JoinPath(r, "super3"), "Games.xml"));
    romCandidates.emplace_back(JoinPath(JoinPath(JoinPath(r, "super3"), "roms"), "dayto2pe.zip"));
  }

  std::string gamesXml = FindFirstExisting(gamesCandidates).value_or(gamesCandidates.front());
  std::string romZip = FindFirstExisting(romCandidates).value_or(romCandidates.front());
  std::string gameName; // leave empty to auto-detect from zip unless argv overrides
  if (argc > 1 && argv[1]) {
    romZip = argv[1];
  }
  if (argc > 2 && argv[2]) {
    gameName = argv[2];
  }
  if (argc > 3 && argv[3]) {
    gamesXml = argv[3];
  }
  if (argc > 4 && argv[4] && argv[4][0] != '\0') {
    host.SetUserDataRoot(argv[4]);
  }

  SDL_Log("Super3 paths: Games.xml=%s ROM=%s", gamesXml.c_str(), romZip.c_str());

  // Kick off loading on a worker thread so we can keep presenting frames and
  // avoid Android's "skipped frames" warnings / ANRs during heavy I/O.
  std::atomic<int> loadState{0}; // 0=loading, 1=loaded (renderers next), -1=failed
  std::thread loaderThread([&]() {
    if (!host.InitLoader(gamesXml)) {
      loadState.store(-1, std::memory_order_release);
      return;
    }
    if (!host.LoadGameFromZip(romZip, gameName)) {
      loadState.store(-1, std::memory_order_release);
      return;
    }
    loadState.store(1, std::memory_order_release);
  });
  loaderThread.detach();

  bool running = true;
  uint32_t lastStatusLog = SDL_GetTicks();
  bool backgrounded = false;
  bool loggedControls = false;
  bool audioOpened = false;
  bool renderFailed = false;
  g_perfCounterFrequency = SDL_GetPerformanceFrequency();
  if (g_perfCounterFrequency == 0)
    g_perfCounterFrequency = 1;
  uint64_t nextFrameTime = 0;
  uint64_t perfCountPerFrame = 0;
  uint64_t refreshRateMilliHz = 0;
  while (running) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      host.inputSystem->HandleEvent(ev);
      if (ev.type == SDL_QUIT) {
        // On Android the surface can be destroyed/recreated when the app is
        // backgrounded; SDL may emit SDL_QUIT in some of these transitions.
        // Prefer quitting only on explicit user intent (back button) or app
        // termination events.
        SDL_Log("SDL_QUIT received (ignored)");
      } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_AC_BACK) {
        running = false; // back button
      } else if (ev.type == SDL_WINDOWEVENT) {
        if (ev.window.event == SDL_WINDOWEVENT_HIDDEN || ev.window.event == SDL_WINDOWEVENT_MINIMIZED) {
          SDL_Log("SDL window hidden/minimized");
          backgrounded = true;
        } else if (ev.window.event == SDL_WINDOWEVENT_SHOWN || ev.window.event == SDL_WINDOWEVENT_RESTORED) {
          SDL_Log("SDL window shown/restored");
          backgrounded = false;
        }
      } else if (ev.type == SDL_APP_DIDENTERBACKGROUND) {
        SDL_Log("SDL app did enter background");
        backgrounded = true;
      } else if (ev.type == SDL_APP_DIDENTERFOREGROUND) {
        SDL_Log("SDL app did enter foreground");
        backgrounded = false;
      } else if (ev.type == SDL_APP_TERMINATING) {
        SDL_Log("SDL app terminating");
        running = false;
      }
    }

    if (backgrounded) {
      SDL_Delay(50);
      continue;
    }

    int winW = 0, winH = 0;
    SDL_GL_GetDrawableSize(window, &winW, &winH);
    if (winW <= 0) winW = 1;
    if (winH <= 0) winH = 1;

    // Clear the full drawable (letterbox included: the back buffer isn't
    // preserved across swaps on Android)
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, winW, winH);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

    const int state = loadState.load(std::memory_order_acquire);
    if (state == 1 && !renderFailed) {
      // Renderers on the first frame, and again when the drawable changes size
      if (!host.AttachRenderers(winW, winH)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Unable to set up the renderers");
        renderFailed = true;
      }
    }

    const bool ready = host.ready.load(std::memory_order_acquire) && !renderFailed;
    if (ready) {
      if (!audioOpened) {
        audioOpened = true;
        SetAudioType(host.game.audio);
        if (Result::OKAY != OpenAudio(host.config)) {
          SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "OpenAudio failed (continuing without audio)");
        }
      }
      if (!loggedControls) {
        loggedControls = true;
        SDL_Log("Controls (touch): bottom-left=COIN, bottom-right=START, top-left=SERVICE, top-right=TEST, left-middle=DPAD/STEER, right-middle=THROTTLE/BRAKE");
      }

      host.RunFrame();

      glDisable(GL_SCISSOR_TEST);
      glViewport(0, 0, winW, winH);
      presenter.Resize(winW, winH);
      RenderCrosshairsIfNeeded(host, presenter);
    }

    SDL_GL_SwapWindow(window);

    const bool throttle = host.config["Throttle"].ValueAsDefault<bool>(true);
    if (throttle) {
      const uint64_t desiredRate = GetDesiredRefreshRateMilliHz(host.config);
      if (desiredRate != refreshRateMilliHz || perfCountPerFrame == 0) {
        refreshRateMilliHz = desiredRate;
        perfCountPerFrame = (g_perfCounterFrequency * 1000) / refreshRateMilliHz;
        if (perfCountPerFrame == 0)
          perfCountPerFrame = 1;
      }
      SuperSleepUntil(nextFrameTime);
      // Advance the deadline by one frame rather than from now, so that time
      // lost on a slow frame is made up and the game (and its audio) average
      // the full rate. After a long stall (loading, pause), start afresh.
      const uint64_t now = SDL_GetPerformanceCounter();
      nextFrameTime += perfCountPerFrame;
      if (nextFrameTime + 4 * perfCountPerFrame < now || nextFrameTime > now + 2 * perfCountPerFrame)
        nextFrameTime = now + perfCountPerFrame;
    } else {
      nextFrameTime = 0;
      perfCountPerFrame = 0;
      refreshRateMilliHz = 0;
    }

    uint32_t t = SDL_GetTicks();
    if (t - lastStatusLog > 2000) {
      lastStatusLog = t;
      SDL_Log("Main loop alive; loadState=%d", state);
    }
  }

  if (host.ready.load(std::memory_order_acquire)) {
    host.SaveNVRAM();
  }
  CloseAudio();
  // The emulator's threads stop before the renderers it draws through go away
  host.emu.reset();
  host.DestroyRenderers();
  presenter.Shutdown();
  SDL_GL_DeleteContext(gl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  g_host = nullptr;
  return 0;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeSetMenuPaused(JNIEnv*, jobject, jboolean paused)
{
  if (!g_host)
    return JNI_FALSE;
  g_host->requestMenuPause.store(paused ? 1 : 0, std::memory_order_release);
  return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeRequestSaveState(JNIEnv*, jobject, jint slot)
{
  if (!g_host)
    return JNI_FALSE;
  const int clamped = (slot < 0) ? 0 : (slot > 9 ? 9 : slot);
  g_host->requestSaveSlot.store(clamped, std::memory_order_release);
  return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeRequestLoadState(JNIEnv*, jobject, jint slot)
{
  if (!g_host)
    return JNI_FALSE;
  const int clamped = (slot < 0) ? 0 : (slot > 9 ? 9 : slot);
  g_host->requestLoadSlot.store(clamped, std::memory_order_release);
  return JNI_TRUE;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeGetLoadedGameName(JNIEnv* env, jobject)
{
  if (!g_host)
    return nullptr;
  if (g_host->game.name.empty())
    return nullptr;
  return env->NewStringUTF(g_host->game.name.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeSetInvertGunAimY(JNIEnv*, jobject, jboolean invert)
{
  AndroidInputSystem::SetInvertGunAimY(invert == JNI_TRUE);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeSetGyroSteer(JNIEnv*, jobject, jfloat steer)
{
  if (!g_host)
    return JNI_FALSE;
  const float clamped = std::clamp((float)steer, -1.0f, 1.0f);
  g_host->inputSystem->SetGyroSteer(clamped);
  return JNI_TRUE;
}

static std::vector<std::string> JStringArrayToVector(JNIEnv* env, jobjectArray array)
{
  std::vector<std::string> out;
  if (!array)
    return out;
  const jsize n = env->GetArrayLength(array);
  for (jsize i = 0; i < n; i++)
  {
    auto str = (jstring)env->GetObjectArrayElement(array, i);
    const char* chars = str ? env->GetStringUTFChars(str, nullptr) : nullptr;
    out.emplace_back(chars ? chars : "");
    if (chars)
      env->ReleaseStringUTFChars(str, chars);
    if (str)
      env->DeleteLocalRef(str);
  }
  return out;
}

// Safe to call before SDL_main has started; the ports are applied on the next controller refresh.
extern "C" JNIEXPORT void JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeSetControllerPorts(JNIEnv* env, jobject, jobjectArray ports, jobjectArray known)
{
  AndroidInputSystem::SetControllerPorts(JStringArrayToVector(env, ports), JStringArrayToVector(env, known));
}

// One "guid\tport\tlooksVirtual\tname" entry per controller SDL reported (port is 0-based, -1 = off).
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_izzy2lost_super3_Super3Activity_nativeGetControllers(JNIEnv* env, jobject)
{
  const auto controllers = AndroidInputSystem::GetDetectedControllers();
  jclass stringClass = env->FindClass("java/lang/String");
  jobjectArray out = env->NewObjectArray((jsize)controllers.size(), stringClass, nullptr);
  for (size_t i = 0; i < controllers.size(); i++)
  {
    const auto& c = controllers[i];
    const std::string line = c.guid + "\t" + std::to_string(c.port) + "\t" + (c.looksVirtual ? "1" : "0") + "\t" + c.name;
    jstring str = env->NewStringUTF(line.c_str());
    env->SetObjectArrayElement(out, (jsize)i, str);
    env->DeleteLocalRef(str);
  }
  return out;
}
