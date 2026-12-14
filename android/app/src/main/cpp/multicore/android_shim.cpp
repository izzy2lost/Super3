#include <SDL.h>
#include <cstdarg>
#include <cstdio>
#include <memory>

#include "OSD/Logger.h"
#include "android_shim.h"

// Routes the emulator's log (OSD/Logger.h: DebugLog/InfoLog/ErrorLog) to
// logcat through SDL. Debug messages are dropped unless asked for: the cores
// log a lot at that level, and logcat is slow.
namespace
{
class CAndroidLogger final : public CLogger
{
public:
  explicit CAndroidLogger(bool debug) : m_debug(debug) {}

  void DebugLog(const char* fmt, va_list vl) override
  {
    if (m_debug)
      Log(SDL_LOG_PRIORITY_DEBUG, fmt, vl);
  }
  void InfoLog(const char* fmt, va_list vl) override { Log(SDL_LOG_PRIORITY_INFO, fmt, vl); }
  void ErrorLog(const char* fmt, va_list vl) override { Log(SDL_LOG_PRIORITY_ERROR, fmt, vl); }

private:
  static void Log(SDL_LogPriority prio, const char* fmt, va_list vl)
  {
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, vl);
    buf[sizeof(buf) - 1] = '\0';
    SDL_LogMessage(SDL_LOG_CATEGORY_APPLICATION, prio, "%s", buf);
  }

  bool m_debug;
};
}

void InstallAndroidLogger(bool debug)
{
  SetLogger(std::make_shared<CAndroidLogger>(debug));
}
