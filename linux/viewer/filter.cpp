#define GL_GLEXT_PROTOTYPES
#include "filter.h"

#include <algorithm>
#include <cmath>

namespace {

// The engine's two passes (third_party/adr-engine finish.cpp: high_frequency), as in the
// Windows and macOS lenses. Both accumulate weighted differences from the centre pixel, so a
// flat area is exactly 0.5. Edges clamp to the region, as the spec clamps to the picture.
const char kVs[] = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
const char kHead[] = R"(#version 330 core
uniform sampler2D S, H;
uniform ivec2 size;
uniform float inv2s2, invSum, gain;
uniform int radius;
uniform bool flip;
out vec4 o;
vec3 at(sampler2D t, ivec2 p) { return texelFetch(t, clamp(p, ivec2(0), size - 1), 0).rgb; }
float weight(int t) { return exp(-float(t * t) * inv2s2) * invSum; }
)";
const char kH[] = R"(
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec3 c = at(S, p), acc = vec3(0);
  for (int t = 1; t <= radius; ++t) acc += weight(t) * ((at(S, p - ivec2(t, 0)) - c) + (at(S, p + ivec2(t, 0)) - c));
  o = vec4(acc, 1);
})";
const char kV[] = R"(
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  if (flip) p.y = size.y - 1 - p.y;
  vec3 c = at(S, p), acc = invSum * at(H, p);
  for (int t = 1; t <= radius; ++t) {
    ivec2 a = p - ivec2(0, t), b = p + ivec2(0, t);
    acc += weight(t) * ((at(H, a) + (at(S, a) - c)) + (at(H, b) + (at(S, b) - c)));
  }
  o = vec4(0.5 - acc * gain, 1);
})";

GLuint program(const char* body, std::string& error) {
  const GLuint p = glCreateProgram();
  auto add = [&](GLenum type, std::initializer_list<const char*> parts) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, GLsizei(parts.size()), parts.begin(), nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[2048]{};
      glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
      error = log;
    }
    glAttachShader(p, s);
    glDeleteShader(s);
  };
  add(GL_VERTEX_SHADER, {kVs});
  add(GL_FRAGMENT_SHADER, {kHead, body});
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok && error.empty()) error = "shader link";
  return p;
}

}  // namespace

namespace hfview {

bool Filter::init(std::string& error) {
  error.clear();
  h_ = program(kH, error);
  v_ = program(kV, error);
  glGenVertexArrays(1, &vao_);
  glGenTextures(1, &hd_);
  glGenFramebuffers(1, &fbo_);
  return error.empty();
}

void Filter::draw(GLuint src, int w, int h, double sigma, double gain, GLuint target, bool flip) {
  if (w_ != w || hh_ != h) {
    // 32-bit float: the horizontal differences are small numbers that the gain multiplies.
    glBindTexture(GL_TEXTURE_2D, hd_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hd_, 0);
    w_ = w, hh_ = h;
  }
  // The engine's weights: float(exp(-t^2 / 2 sigma^2)) / their sum.
  sigma = std::max(sigma, 1e-3);
  const int r = std::max(1, int(std::ceil(3 * sigma)));
  double sum = 0;
  for (int t = 0; t <= r; ++t) {
    const float wt = float(std::exp(-.5 * t * t / (sigma * sigma)));
    sum += t ? 2 * wt : wt;
  }
  glDisable(GL_BLEND);
  glViewport(0, 0, w, h);
  glBindVertexArray(vao_);
  for (int pass = 0; pass < 2; ++pass) {
    const GLuint p = pass ? v_ : h_;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, pass ? hd_ : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src);
    glBindFramebuffer(GL_FRAMEBUFFER, pass ? target : fbo_);
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "S"), 0);
    glUniform1i(glGetUniformLocation(p, "H"), 1);
    glUniform2i(glGetUniformLocation(p, "size"), w, h);
    glUniform1f(glGetUniformLocation(p, "inv2s2"), float(.5 / (sigma * sigma)));
    glUniform1f(glGetUniformLocation(p, "invSum"), float(1 / sum));
    glUniform1f(glGetUniformLocation(p, "gain"), float(gain));
    glUniform1i(glGetUniformLocation(p, "radius"), r);
    glUniform1i(glGetUniformLocation(p, "flip"), flip);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
}

}  // namespace hfview
