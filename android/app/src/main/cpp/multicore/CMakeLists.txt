# Second emulator core: Sega Model 1, Model 2 and System 32.
#
# Built from the current Supermodel sources vendored in Cores/Supermodel (see
# Cores/Supermodel/SOURCE.txt), into its own library, libsupermodel_multi.so.
# The Model 3 core (libsuper3.so, see ../model3core) is not touched by any of this: the
# two libraries share no sources, and the app runs this one in a separate
# process (MultiCoreActivity).
#
# Included from ../CMakeLists.txt after SDL2 and SDL2_net are set up.

set(MULTI_ROOT "${REPO_ROOT}/Cores/Supermodel")

file(GLOB_RECURSE MULTI_SOURCES
  "${MULTI_ROOT}/Src/*.cpp"
  "${MULTI_ROOT}/Src/*.c"
)

set(MULTI_SOURCES_NORM "")
foreach(src ${MULTI_SOURCES})
  string(REPLACE "\\" "/" src_norm "${src}")
  list(APPEND MULTI_SOURCES_NORM "${src_norm}")
endforeach()
set(MULTI_SOURCES "${MULTI_SOURCES_NORM}")

# Everything the desktop build compiles, minus the desktop front end, the
# debugger, tests, the desktop OpenGL renderers, the Real3D PRO-1000 and the
# Model 3's own renderers (Model 3 games run on the other core).
set(MULTI_EXCLUDE_REGEX
  # Front end, platform code and tools
  "/Src/OSD/SDL/(Main|Gui|SDLInputSystem|Crosshair|NetOutputs|Audio)\\.cpp$|"
  "/Src/OSD/SDL/SDLMain_tmpl\\.m$|"
  "/Src/OSD/(Windows|OSX|Unix)/|"
  "/Src/OSD/ConsoleInput\\.cpp$|"
  "/Src/Debugger/|"
  "/Src/Tests/|"
  # Code generators (their output is in ../generated) and files included by others
  "/Src/CPU/68K/Musashi/(m68k_in|m68kmake)\\.c$|"
  "/Src/CPU/68K/Turbo68K/|"
  "/Src/CPU/PowerPC/(ppc603|ppc_ops)\\.c$|"
  "/Src/Sound/SCSPLFO\\.cpp$|"
  # Desktop OpenGL only
  "/Src/Pkgs/GL/|"
  "/Src/Pkgs/glew\\.c$|"
  "/Src/Pkgs/imgui/|"
  # Real3D renderers (Model 3, PRO-1000) and the PRO-1000 (New3D's
  # GLSLShader is kept: the Model 1/2 and System 32 renderers use it)
  "/Src/Graphics/Legacy3D/|"
  "/Src/Graphics/New3D/(Mat4|Model|New3D|PolyHeader|R3DFloat|R3DFrameBuffers|R3DScrollFog|R3DShader|TextureBank|VBO|Vec)\\.cpp$|"
  "/Src/Pro1000/|"
  "/Src/Graphics/Pro1000Render2D\\.cpp$"
)
string(JOIN "" MULTI_EXCLUDE_REGEX ${MULTI_EXCLUDE_REGEX})
list(FILTER MULTI_SOURCES EXCLUDE REGEX "${MULTI_EXCLUDE_REGEX}")

add_library(supermodel_multi SHARED
  native-lib.cpp
  default_config.cpp
  android_shim.cpp
  android_audio.cpp
  android_input_system.cpp
  gles_presenter.cpp
  compat/gles_compat.cpp
  ${MULTI_SOURCES}
  ${M68K_GENERATED_SOURCES}
)

target_compile_definitions(supermodel_multi PRIVATE ANDROID __ANDROID__ NET_BOARD GLEW_STATIC)

# Src/ files include each other by bare name from their own directories (the
# desktop Makefile adds every source directory), so the same here.
set(MULTI_INCLUDE_DIRS "")
foreach(src ${MULTI_SOURCES})
  get_filename_component(dir "${src}" DIRECTORY)
  list(APPEND MULTI_INCLUDE_DIRS "${dir}")
endforeach()
list(REMOVE_DUPLICATES MULTI_INCLUDE_DIRS)

target_include_directories(supermodel_multi PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/compat"     # GL/glew.h -> OpenGL ES 3.2 (before Src/Pkgs)
  "${MULTI_ROOT}/Src"
  "${MULTI_ROOT}/Src/OSD"
  "${MULTI_ROOT}/Src/OSD/SDL"
  "${MULTI_ROOT}/Src/CPU/68K/Musashi"
  "${M68K_GENERATED_DIR}"
  ${MULTI_INCLUDE_DIRS}
)

target_link_libraries(supermodel_multi PRIVATE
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
target_link_options(supermodel_multi PRIVATE "-Wl,-z,max-page-size=16384")

# m68kcpu.c defines a "uint" macro before it includes <stdio.h>, which clashes
# with the NDK's own typedef; include stdio.h first (the source stays as is).
set_source_files_properties("${MULTI_ROOT}/Src/CPU/68K/Musashi/m68kcpu.c"
  TARGET_DIRECTORY supermodel_multi
  PROPERTIES COMPILE_OPTIONS "-include;stdio.h")
