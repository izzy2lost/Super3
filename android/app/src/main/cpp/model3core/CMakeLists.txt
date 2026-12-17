# The Model 3 core (libsuper3.so), built from the emulator of the libretro
# Supermodel fork vendored in Cores/Libretro-Supermodel (see its SOURCE.txt):
# upstream Supermodel plus an ARM64 PowerPC JIT and renderer fixes. Only the
# emulator is used; the Android front end is here (native-lib.cpp) and shares
# its input, audio, logging and presenter code with the Model 1/2/System 32
# core in ../multicore.
#
# Included from ../CMakeLists.txt (SUPER3_MODEL3_CORE=libretro, the default)
# after SDL2 and SDL2_net are set up. With SUPER3_MODEL3_CORE=legacy the
# original core is built from Src/ instead, also as libsuper3.so.

set(M3_ROOT "${REPO_ROOT}/Cores/Libretro-Supermodel")
set(MULTI_GLUE "${CMAKE_CURRENT_LIST_DIR}/../multicore")

option(SUPER3_PPC_JIT "Build the ARM64 PowerPC JIT into the Model 3 core" ON)

file(GLOB_RECURSE M3_SOURCES
  "${M3_ROOT}/Src/*.cpp"
  "${M3_ROOT}/Src/*.c"
)

set(M3_SOURCES_NORM "")
foreach(src ${M3_SOURCES})
  string(REPLACE "\\" "/" src_norm "${src}")
  list(APPEND M3_SOURCES_NORM "${src_norm}")
endforeach()
set(M3_SOURCES "${M3_SOURCES_NORM}")

# Everything the libretro core compiles for Android, minus its libretro front end
# (not vendored) and the desktop front end, debugger and tools.
set(M3_EXCLUDE_REGEX
  # Front end, platform code and tools
  "/Src/OSD/SDL/(Main|Gui|SDLInputSystem|Crosshair|Audio)\\.cpp$|"
  "/Src/OSD/SDL/SDLMain_tmpl\\.m$|"
  "/Src/OSD/(Windows|OSX|Unix)/|"
  "/Src/Debugger/|"
  "/Src/Tests/|"
  "/Src/Util/Test_|"
  "/Src/ugui_tools\\.c$|"
  "/Src/Inputs/(Linux_evdev|Manymouse|X11_xinput2)\\.c$|"
  "/Src/Network/TCPSendAsync\\.cpp$|"
  "/Src/Model3/53C810Disasm\\.cpp$|"        # a disassembler, for the debugger
  # Code generators (their output is in Musashi/generated) and files included by others
  "/Src/CPU/68K/Musashi/(m68k_in|m68kmake)\\.c$|"
  "/Src/CPU/68K/Turbo68K/|"
  "/Src/CPU/PowerPC/(ppc603|ppc_ops)\\.c$|"
  "/Src/CPU/PowerPC/Jit/|"
  "/Src/Sound/SCSPLFO\\.cpp$|"
  # Desktop OpenGL only: GLEW, ImGui and Legacy3D (the fork's Android build
  # leaves Legacy3D out too)
  "/Src/Pkgs/GL/|"
  "/Src/Pkgs/glew\\.c$|"
  "/Src/Pkgs/imgui/|"
  "/Src/Graphics/Legacy3D/"
)
string(JOIN "" M3_EXCLUDE_REGEX ${M3_EXCLUDE_REGEX})
list(FILTER M3_SOURCES EXCLUDE REGEX "${M3_EXCLUDE_REGEX}")

if(SUPER3_PPC_JIT AND ANDROID_ABI STREQUAL "arm64-v8a")
  list(APPEND M3_SOURCES "${M3_ROOT}/Src/CPU/PowerPC/Jit/JitArm64.cpp")
  set(M3_HAVE_JIT ON)
endif()

add_library(super3 SHARED
  native-lib.cpp
  default_config.cpp
  "${MULTI_GLUE}/android_shim.cpp"
  "${MULTI_GLUE}/android_audio.cpp"
  "${MULTI_GLUE}/android_input_system.cpp"
  "${MULTI_GLUE}/gles_presenter.cpp"
  ${M3_SOURCES}
)

# As the fork's Android build (jni/Android.mk), without its libretro front end
target_compile_definitions(super3 PRIVATE
  ANDROID __ANDROID__ NET_BOARD PSS_STYLE=1
  GLES gles HAVE_OPENGLES=1 HAVE_OPENGLES3=1 CORE_GLES __glext_h_ __GLEXT_H_
  SUPER3_MODEL3_CORE_LIBRETRO
)
if(M3_HAVE_JIT)
  target_compile_definitions(super3 PRIVATE HAVE_PPC_JIT HAVE_NEON __ARM_NEON__)
endif()

# Src/ files include each other by bare name from their own directories (the
# desktop Makefile adds every source directory), so the same here.
set(M3_INCLUDE_DIRS "")
foreach(src ${M3_SOURCES})
  get_filename_component(dir "${src}" DIRECTORY)
  list(APPEND M3_INCLUDE_DIRS "${dir}")
endforeach()
list(REMOVE_DUPLICATES M3_INCLUDE_DIRS)

target_include_directories(super3 PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}"
  "${MULTI_GLUE}"                          # android_shim.h, android_input_system.h, gles_presenter.h
  "${M3_ROOT}/Src/OSD/Android/include"     # GL/glew.h -> OpenGL ES 3 (the fork's own)
  "${M3_ROOT}/Src"
  "${M3_ROOT}/Src/OSD"
  "${M3_ROOT}/Src/OSD/SDL"
  "${M3_ROOT}/Src/CPU/68K/Musashi"
  "${M3_ROOT}/Src/CPU/68K/Musashi/generated"
  ${M3_INCLUDE_DIRS}
)

target_link_libraries(super3 PRIVATE
  ${log-lib}
  ${android-lib}
  ${z-lib}
  ${egl-lib}
  ${glesv3-lib}
  SDL2::SDL2
  ${SDL2_NET_TARGET}
)

# 16 KB page alignment, which Google Play requires of native code for
# Android 15+ devices.
target_link_options(super3 PRIVATE "-Wl,-z,max-page-size=16384" "-Wl,--no-undefined")

# m68kcpu.c defines a "uint" macro before it includes <stdio.h>, which clashes
# with the NDK's own typedef; include stdio.h first (the source stays as is).
set_source_files_properties("${M3_ROOT}/Src/CPU/68K/Musashi/m68kcpu.c"
  TARGET_DIRECTORY super3
  PROPERTIES COMPILE_OPTIONS "-include;stdio.h")
