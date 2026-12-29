// The High frequency view (spec v1) as an OpenGL 3.3 filter. A context must be current.
#pragma once
#include <GL/glcorearb.h>

#include <string>

namespace hfview {

class Filter {
 public:
  bool init(std::string& error);
  // src: a texture whose row 0 is the top of the picture. Draws its view into the framebuffer
  // target (w x h, the size of src). flip: target is a window, whose row 0 is at the bottom.
  void draw(GLuint src, int w, int h, double sigma, double gain, GLuint target, bool flip);

 private:
  GLuint h_ = 0, v_ = 0, vao_ = 0, hd_ = 0, fbo_ = 0;
  int w_ = 0, hh_ = 0;
};

}  // namespace hfview
