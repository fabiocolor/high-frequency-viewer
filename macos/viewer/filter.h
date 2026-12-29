// The High frequency view (spec v1) as a Metal filter.
#pragma once
#import <Metal/Metal.h>

#include <string>
#include <vector>

namespace hfview {

struct Hole { int x0, y0, x1, y1; };  // region pixels left transparent (another window is in front there)

class Filter {
 public:
  bool init(id<MTLDevice> dev, MTLPixelFormat target, std::string& error);
  // Draws the view of the w x h region of src at (ox, oy) into dst (w x h). sigma in src pixels.
  bool encode(id<MTLCommandBuffer> cmd, id<MTLTexture> src, int ox, int oy, int w, int h, double sigma, double gain,
              const std::vector<Hole>& holes, id<MTLTexture> dst);
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;

 private:
  id<MTLRenderPipelineState> h_ = nil, v_ = nil;
  id<MTLTexture> hd_ = nil;
};

}  // namespace hfview
