// GRINCH backdrop blur implementation. See internal/blur.h.
#include "internal/blur.h"
#include "core/util.h"
#include <wingdi.h> // wglGetProcAddress (excluded by WIN32_LEAN_AND_MEAN)
#include <GL/gl.h>
#include <string>
#include <cstring>

namespace grinch::internal::blur {

// Constants missing from the Windows GL 1.1 header.
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_BLEND_SRC_RGB
#define GL_BLEND_SRC_RGB 0x80C8
#define GL_BLEND_DST_RGB 0x80C9
#endif
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
// GL 1.5+ pointer-sized type, missing from the Windows GL 1.1 header.
#ifndef GLsizeiptr
typedef ptrdiff_t GLsizeiptr;
#endif
#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif

// ---- GL 2.0+ function table (resolved from the current context) ----
#define GLPFN(name, ret, params) static ret (APIENTRY *p_##name) params = nullptr
GLPFN(glActiveTexture, void, (GLenum));
GLPFN(glGenFramebuffers, void, (GLsizei, GLuint*));
GLPFN(glBindFramebuffer, void, (GLenum, GLuint));
GLPFN(glFramebufferTexture2D, void, (GLenum, GLenum, GLenum, GLuint, GLint));
GLPFN(glCheckFramebufferStatus, GLenum, (GLenum));
GLPFN(glCreateShader, GLuint, (GLenum));
GLPFN(glShaderSource, void, (GLuint, GLsizei, const char* const*, const GLint*));
GLPFN(glCompileShader, void, (GLuint));
GLPFN(glGetShaderiv, void, (GLuint, GLenum, GLint*));
GLPFN(glGetShaderInfoLog, void, (GLuint, GLsizei, GLsizei*, char*));
GLPFN(glCreateProgram, GLuint, ());
GLPFN(glAttachShader, void, (GLuint, GLuint));
GLPFN(glLinkProgram, void, (GLuint));
GLPFN(glGetProgramiv, void, (GLuint, GLenum, GLint*));
GLPFN(glUseProgram, void, (GLuint));
GLPFN(glGetUniformLocation, GLint, (GLuint, const char*));
GLPFN(glUniform1f, void, (GLint, GLfloat));
GLPFN(glUniform2f, void, (GLint, GLfloat, GLfloat));
GLPFN(glGenVertexArrays, void, (GLsizei, GLuint*));
GLPFN(glBindVertexArray, void, (GLuint));
GLPFN(glBindBuffer, void, (GLenum, GLuint));
GLPFN(glGenBuffers, void, (GLsizei, GLuint*));
GLPFN(glBufferData, void, (GLenum, GLsizeiptr, const void*, GLenum));
GLPFN(glVertexAttribPointer, void, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*));
GLPFN(glEnableVertexAttribArray, void, (GLuint));
GLPFN(glDrawArrays, void, (GLenum, GLint, GLsizei));

static bool g_fnOk = false;
static void resolveFns() {
  if (g_fnOk) return;
  struct Entry { void** p; const char* n; };
  Entry table[] = {
    {(void**)&p_glActiveTexture, "glActiveTexture"},
    {(void**)&p_glGenFramebuffers, "glGenFramebuffers"}, {(void**)&p_glBindFramebuffer, "glBindFramebuffer"},
    {(void**)&p_glFramebufferTexture2D, "glFramebufferTexture2D"}, {(void**)&p_glCheckFramebufferStatus, "glCheckFramebufferStatus"},
    {(void**)&p_glCreateShader, "glCreateShader"}, {(void**)&p_glShaderSource, "glShaderSource"},
    {(void**)&p_glCompileShader, "glCompileShader"}, {(void**)&p_glGetShaderiv, "glGetShaderiv"},
    {(void**)&p_glGetShaderInfoLog, "glGetShaderInfoLog"}, {(void**)&p_glCreateProgram, "glCreateProgram"},
    {(void**)&p_glAttachShader, "glAttachShader"}, {(void**)&p_glLinkProgram, "glLinkProgram"},
    {(void**)&p_glGetProgramiv, "glGetProgramiv"}, {(void**)&p_glUseProgram, "glUseProgram"},
    {(void**)&p_glGetUniformLocation, "glGetUniformLocation"}, {(void**)&p_glUniform1f, "glUniform1f"},
    {(void**)&p_glUniform2f, "glUniform2f"}, {(void**)&p_glGenVertexArrays, "glGenVertexArrays"},
    {(void**)&p_glBindVertexArray, "glBindVertexArray"}, {(void**)&p_glBindBuffer, "glBindBuffer"},
    {(void**)&p_glGenBuffers, "glGenBuffers"}, {(void**)&p_glBufferData, "glBufferData"},
    {(void**)&p_glVertexAttribPointer, "glVertexAttribPointer"}, {(void**)&p_glEnableVertexAttribArray, "glEnableVertexAttribArray"},
    {(void**)&p_glDrawArrays, "glDrawArrays"},
  };
  for (auto& e : table) {
    PROC p = wglGetProcAddress(e.n);
    if (!p) p = (PROC)GetProcAddress(GetModuleHandleA("opengl32.dll"), e.n);
    if (!p) { dlogf("blur: missing %s", e.n); return; }
    *e.p = p;
  }
  g_fnOk = true;
}

// ---- resources ----
static GLuint g_src = 0, g_fbo[2] = { 0,0 }, g_tex[2] = { 0,0 };
static GLuint g_progCopy = 0, g_progBlur = 0, g_progDraw = 0, g_vao = 0, g_vbo = 0;
static int g_w = 0, g_h = 0, g_sw = 0, g_sh = 0;
static bool g_ok = false;

static const char* VS = R"(#version 150
in vec2 aPos;
out vec2 vUV;
void main() { vUV = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }
)";

static GLuint compile(GLenum type, const char* src) {
  GLuint s = p_glCreateShader(type);
  p_glShaderSource(s, 1, &src, nullptr);
  p_glCompileShader(s);
  GLint ok = 0; p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024]; p_glGetShaderInfoLog(s, sizeof(log), nullptr, log);
    dlogf("blur: shader error: %s", log);
    return 0;
  }
  return s;
}
static GLuint link(const char* fs) {
  GLuint vs = compile(GL_VERTEX_SHADER, VS), f = compile(GL_FRAGMENT_SHADER, fs);
  if (!vs || !f) return 0;
  GLuint p = p_glCreateProgram();
  p_glAttachShader(p, vs); p_glAttachShader(p, f);
  p_glLinkProgram(p);
  GLint ok = 0; p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { dlogf("blur: link failed"); return 0; }
  return p;
}

static const char* FS_COPY = R"(#version 150
in vec2 vUV; out vec4 o;
uniform sampler2D uTex;
void main() { o = texture(uTex, vUV); }
)";

static const char* FS_BLUR = R"(#version 150
in vec2 vUV; out vec4 o;
uniform sampler2D uTex;
uniform vec2 uDir;
void main() {
  vec4 c = texture(uTex, vUV) * 0.227027;
  vec2 o1 = uDir * 1.384615, o2 = uDir * 3.230769; // linear-sampled 9-tap gaussian
  c += (texture(uTex, vUV + o1) + texture(uTex, vUV - o1)) * 0.316216;
  c += (texture(uTex, vUV + o2) + texture(uTex, vUV - o2)) * 0.070270;
  o = c;
}
)";

static const char* FS_DRAW = R"(#version 150
in vec2 vUV; out vec4 o;
uniform sampler2D uTex;
uniform float uDim;
uniform float uAlpha;
void main() {
  vec3 c = texture(uTex, vUV).rgb;
  c = mix(c, vec3(0.0667, 0.0667, 0.0700), uDim); // toward GRINCH bg (#111)
  o = vec4(c, uAlpha);
}
)";

void ensure(int w, int h) {
  resolveFns();
  if (!g_fnOk) return;
  if (!g_ok) {
    g_progCopy = link(FS_COPY);
    g_progBlur = link(FS_BLUR);
    g_progDraw = link(FS_DRAW);
    if (!g_progCopy || !g_progBlur || !g_progDraw) return;
    float tri[] = { -1,-1, 3,-1, -1,3 }; // fullscreen triangle
    p_glGenVertexArrays(1, &g_vao);
    p_glBindVertexArray(g_vao);
    p_glGenBuffers(1, &g_vbo);
    p_glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    p_glEnableVertexAttribArray(0);
    p_glBindVertexArray(0);
    glGenTextures(2, g_tex);
    p_glGenFramebuffers(2, g_fbo);
    g_ok = true;
    dlogf("blur: ready");
  }
  if (w != g_w || h != g_h) {
    g_w = w; g_h = h;
    g_sw = (w + 3) / 4; g_sh = (h + 3) / 4; // 1/4 res ping-pong targets
    glDeleteTextures(1, &g_src);
    glGenTextures(1, &g_src);
    glBindTexture(GL_TEXTURE_2D, g_src);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    for (int i = 0; i < 2; i++) {
      glBindTexture(GL_TEXTURE_2D, g_tex[i]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_sw, g_sh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo[i]);
      p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_tex[i], 0);
      if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != 36053) dlogf("blur: fbo %d incomplete", i);
    }
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
}

// Saved GL state so the game's pipeline is untouched.
struct GlSave {
  GLint vp[4], fbo, prog, tex, vao, ab;
  GLboolean blend, cull, depth;
  // sane defaults: if the query ever fails, restore() must not pass garbage
  GLint blendSrc = GL_ONE, blendDst = GL_ZERO;
  void grab() {
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &ab);
    blend = glIsEnabled(GL_BLEND); cull = glIsEnabled(GL_CULL_FACE); depth = glIsEnabled(GL_DEPTH_TEST);
    glGetIntegerv(GL_BLEND_SRC_RGB, &blendSrc); glGetIntegerv(GL_BLEND_DST_RGB, &blendDst);
    glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST);
  }
  void restore() {
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    p_glUseProgram(prog);
    p_glBindVertexArray(vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, ab);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    if (blend) glEnable(GL_BLEND); if (cull) glEnable(GL_CULL_FACE); if (depth) glEnable(GL_DEPTH_TEST);
    glBlendFunc(blendSrc, blendDst);
    glBindTexture(GL_TEXTURE_2D, tex);
  }
};

void drawBackdrop(float dim, float alpha, int strength) {
  if (!g_ok || g_w <= 0) return;
  GlSave sv; sv.grab();

  p_glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_src);
  glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, g_w, g_h);

  p_glBindVertexArray(g_vao);

  // downsample -> tex0
  p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo[0]);
  glViewport(0, 0, g_sw, g_sh);
  p_glUseProgram(g_progCopy);
  glBindTexture(GL_TEXTURE_2D, g_src);
  p_glDrawArrays(GL_TRIANGLES, 0, 3);

  // H/V pairs at 1/4 res (linear-sampled 9-tap each), each wider than the last: the
  // narrower ones before it smooth out the gaps a wide pass would leave
  p_glUseProgram(g_progBlur);
  const int pairs = strength < 1 ? 1 : strength > 20 ? 20 : strength;
  for (int it = 0; it < pairs; it++) {
    float spread = 1.f + it * 0.5f, dx = spread / g_sw, dy = spread / g_sh;
    struct Pass { int from, to; float x, y; } passes[] = { {0, 1, dx, 0.f}, {1, 0, 0.f, dy} };
    for (auto& ps : passes) {
      p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo[ps.to]);
      glBindTexture(GL_TEXTURE_2D, g_tex[ps.from]);
      p_glUniform2f(p_glGetUniformLocation(g_progBlur, "uDir"), ps.x, ps.y);
      p_glDrawArrays(GL_TRIANGLES, 0, 3);
    }
  }

  // draw it over the whole screen, faded in with the menu
  p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, g_w, g_h);
  p_glUseProgram(g_progDraw);
  glBindTexture(GL_TEXTURE_2D, g_tex[0]);
  p_glUniform1f(p_glGetUniformLocation(g_progDraw, "uDim"), dim);
  p_glUniform1f(p_glGetUniformLocation(g_progDraw, "uAlpha"), alpha);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  p_glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND); // restore() only turns on what was on

  sv.restore();
}

} // namespace grinch::internal::blur
