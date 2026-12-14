// OpenGL ES side of compat/GL/glew.h: shader translation and the desktop-only
// entry points the emulator's renderers call.

#include <GLES3/gl32.h>
#include <SDL.h>

#include <cstring>
#include <string>
#include <vector>

extern "C" int Super3_HasGLES32(void)
{
  static int s_cached = -1;
  if (s_cached < 0)
  {
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major == 0)
      return 0; // no context yet: ask again later
    s_cached = (major > 3 || (major == 3 && minor >= 2)) ? 1 : 0;
  }
  return s_cached;
}

static bool IsIdentChar(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Removes every occurrence of the keyword (as a whole word)
static void StripKeyword(std::string& s, const char* word)
{
  const size_t n = strlen(word);
  size_t pos = 0;
  while ((pos = s.find(word, pos)) != std::string::npos)
  {
    const bool startOk = pos == 0 || !IsIdentChar(s[pos - 1]);
    const bool endOk = pos + n >= s.size() || !IsIdentChar(s[pos + n]);
    if (startOk && endOk)
      s.erase(pos, n);
    else
      pos += n;
  }
}

// Desktop GLSL (#version 1xx-4xx [core]) to GLSL ES 3.x. The renderers are
// written so that what's left is valid ES: explicit conversions, no
// fixed-function built-ins. What differs is the version line, the precision
// (ES has no default for floats in fragment shaders, nor for most samplers)
// and interpolation qualifiers ES lacks.
static std::string TranslateShader(const std::string& src)
{
  const bool es32 = Super3_HasGLES32() != 0;
  std::string s = src;

  // ES wants #version as the very first characters (desktop GLSL allows
  // whitespace before it, and the renderers' raw strings start with a
  // newline): the old line is removed and the new one put at the start
  const size_t ver = s.find("#version");
  if (ver != std::string::npos)
  {
    size_t eol = s.find('\n', ver);
    if (eol == std::string::npos)
      eol = s.size();
    if (s.substr(ver, eol - ver).find(" es") != std::string::npos)
      return s;   // already GLSL ES (the Android code's own shaders)
    s.erase(0, eol);  // (only whitespace precedes it)
  }
  s.insert(0, es32 ? "#version 320 es\n" : "#version 300 es\n");

  // After the version line and any #extension lines that follow it
  size_t insertAt = s.find('\n') + 1;
  while (true)
  {
    size_t p = insertAt;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n'))
      p++;
    if (s.compare(p, 10, "#extension") != 0)
      break;
    size_t eol = s.find('\n', p);
    insertAt = (eol == std::string::npos) ? s.size() : eol + 1;
  }

  std::string precision =
    "precision highp float;\n"
    "precision highp int;\n"
    "precision highp sampler2D;\n"
    "precision highp isampler2D;\n"
    "precision highp usampler2D;\n"
    "precision highp sampler2DArray;\n"
    "precision highp usampler2DArray;\n"
    "precision highp sampler3D;\n";
  if (es32)
  {
    precision +=
      "precision highp samplerBuffer;\n"
      "precision highp isamplerBuffer;\n"
      "precision highp usamplerBuffer;\n";
  }
  s.insert(insertAt, precision);

  // No screen space interpolation in ES (only an NVIDIA extension): these
  // become perspective correct, which is what the triangles need anyway
  StripKeyword(s, "noperspective");
  if (!es32)
    StripKeyword(s, "precise");

  return s;
}

#undef glShaderSource
extern "C" void Super3_glShaderSource(GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length)
{
  std::string joined;
  for (GLsizei i = 0; i < count; i++)
  {
    if (!string[i])
      continue;
    if (length && length[i] >= 0)
      joined.append(string[i], (size_t)length[i]);
    else
      joined.append(string[i]);
  }

  const std::string translated = TranslateShader(joined);
  const GLchar* p = translated.c_str();
  glShaderSource(shader, 1, &p, nullptr);
}

extern "C" void Super3_glDrawBuffer(GLenum buf)
{
  GLint fbo = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
  if (fbo == 0)
  {
    // Default framebuffer: GL_BACK or GL_NONE only
    GLenum b = (buf == GL_NONE) ? GL_NONE : GL_BACK;
    glDrawBuffers(1, &b);
    return;
  }
  // A framebuffer object: GL_COLOR_ATTACHMENTi must be at index i
  if (buf == GL_NONE)
  {
    GLenum b = GL_NONE;
    glDrawBuffers(1, &b);
    return;
  }
  if (buf >= GL_COLOR_ATTACHMENT0 && buf <= GL_COLOR_ATTACHMENT0 + 7)
  {
    GLenum bufs[8];
    const int index = (int)(buf - GL_COLOR_ATTACHMENT0);
    for (int i = 0; i < index; i++)
      bufs[i] = GL_NONE;
    bufs[index] = buf;
    glDrawBuffers(index + 1, bufs);
  }
}
