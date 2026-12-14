#pragma once

#include "Util/NewConfig.h"

// Sends the emulator's log messages to logcat (debug level only if asked).
void InstallAndroidLogger(bool debug);

// Upstream's default settings (OSD/SDL/Main.cpp's DefaultConfig(), which isn't
// built on Android): every setting the cores read, so none is missing.
Util::Config::Node AndroidDefaultConfig();
