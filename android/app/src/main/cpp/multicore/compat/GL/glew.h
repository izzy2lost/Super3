#pragma once

// Android stand-in for GLEW: the emulator's renderers (Src/Graphics) are
// written for desktop OpenGL 4.1 core and include <GL/glew.h>. On Android
// they're built against OpenGL ES 3.2 instead, which has nearly everything
// they use. This header maps the few desktop-only entry points onto their ES
// equivalents and routes glShaderSource() through a translator that turns the
// desktop GLSL (#version 410 core) into GLSL ES 3.20 (see gles_compat.cpp).
//
// Keep upstream sources free of Android #ifdefs where this header can absorb
// the difference, so that merging upstream stays easy.

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#ifdef __cplusplus
extern "C" {
#endif

// --- GLEW itself (only Main.cpp calls these; harmless stubs) ---------------
#define GLEW_OK 0
#define GLEW_VERSION_4_1 1
static inline GLenum glewInit(void) { return GLEW_OK; }
static inline const GLubyte* glewGetErrorString(GLenum) { return (const GLubyte*)"GLES"; }

// --- Shader source: desktop GLSL -> GLSL ES 3.20 ---------------------------
void Super3_glShaderSource(GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length);
#define glShaderSource Super3_glShaderSource

// --- Desktop-only calls -----------------------------------------------------
// glDrawBuffer(): ES only has glDrawBuffers(). For the default framebuffer the
// only valid value is GL_BACK (or GL_NONE).
void Super3_glDrawBuffer(GLenum buf);
#define glDrawBuffer Super3_glDrawBuffer

static inline void Super3_glClearDepth(double depth) { glClearDepthf((GLfloat)depth); }
#define glClearDepth Super3_glClearDepth

static inline void Super3_glDepthRange(double n, double f) { glDepthRangef((GLfloat)n, (GLfloat)f); }
#define glDepthRange Super3_glDepthRange

// Fixed-function matrix modes: only referenced, never used, by the GL 4.1 core
// renderers.
#ifndef GL_MODELVIEW
#define GL_MODELVIEW  0x1700
#define GL_PROJECTION 0x1701
#endif

// BGRA uploads: a 0xAARRGGBB pixel (GL_BGRA + GL_UNSIGNED_INT_8_8_8_8_REV on a
// little endian CPU) is the bytes B, G, R, A. ES has no such format; the
// renderers that use it upload as GL_RGBA/GL_UNSIGNED_BYTE and swap red and
// blue with the texture swizzle (Super3_SwizzleBGRA()).
#ifndef GL_BGRA
#define GL_BGRA GL_RGBA
#endif
#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV GL_UNSIGNED_BYTE
#endif
static inline void Super3_SwizzleBGRA(void)
{
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
}

// Depth/stencil read back (New3D's line of sight test reads the stencil):
// ES can't glReadPixels() depth or stencil. The renderer checks this.
#ifndef GL_FLOAT_32_UNSIGNED_INT_24_8_REV
#define GL_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DAD
#endif

// sRGB write control (Model 1/2 renderer, Transparency = 2 only): ES has it as
// GL_EXT_sRGB_write_control, which most GPUs offer. Without the extension the
// calls fail harmlessly and writes to the sRGB frame buffer always convert.
#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9   // GL_FRAMEBUFFER_SRGB_EXT
#endif

// System 32 GPU renderer: 16 bit normalized textures (GL_EXT_texture_norm16)
// and logical operations (none in ES) for shadow sprites. Neither exists in
// core ES, so on Android System 32 uses its software renderer
// (System32SoftwareRender, forced in native-lib.cpp); these only let the GPU
// path compile.
#ifndef GL_RG16
#define GL_RG16 0x822C               // GL_RG16_EXT
#endif
#ifndef GL_COLOR_LOGIC_OP
#define GL_COLOR_LOGIC_OP 0x0BF2
#endif
#ifndef GL_AND
#define GL_AND 0x1501
#endif
static inline void Super3_glLogicOp(GLenum) {}
#define glLogicOp Super3_glLogicOp

#define SUPER3_GLES 1

// True when the context is OpenGL ES 3.2 (geometry shaders, texture buffers).
// A 3.0/3.1 context still runs the renderers that don't need them.
int Super3_HasGLES32(void);

#ifdef __cplusplus
}
#endif
