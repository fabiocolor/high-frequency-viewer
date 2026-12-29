#import "filter.h"

#include <algorithm>
#include <cmath>

namespace {

// The engine's two passes (third_party/adr-engine finish.cpp: high_frequency), as in the
// Windows lens. Both accumulate weighted differences from the centre pixel, so a flat area is
// exactly 0.5. Edges clamp to the region, as the spec clamps to the picture.
NSString* const kShader = @R"(
#include <metal_stdlib>
using namespace metal;
struct Params { int2 origin, size; float inv2s2, invSum, gain; int radius, holes; };
vertex float4 vs(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}
static float3 src(texture2d<float> t, constant Params& k, int2 p) {
  return t.read(uint2(k.origin + clamp(p, int2(0), k.size - 1))).rgb;
}
static float3 hd(texture2d<float> t, constant Params& k, int2 p) { return t.read(uint2(clamp(p, int2(0), k.size - 1))).rgb; }
fragment float4 psH(float4 pos [[position]], constant Params& k [[buffer(0)]], texture2d<float> S [[texture(0)]]) {
  int2 p = int2(pos.xy);
  float3 c = src(S, k, p), acc = 0;
  for (int t = 1; t <= k.radius; ++t) {
    float w = precise::exp(-float(t * t) * k.inv2s2) * k.invSum;
    acc += w * ((src(S, k, p - int2(t, 0)) - c) + (src(S, k, p + int2(t, 0)) - c));
  }
  return float4(acc, 1);
}
fragment float4 psV(float4 pos [[position]], constant Params& k [[buffer(0)]], constant int4* holes [[buffer(1)]],
                    texture2d<float> S [[texture(0)]], texture2d<float> H [[texture(1)]]) {
  int2 p = int2(pos.xy);
  for (int i = 0; i < k.holes; ++i)
    if (p.x >= holes[i].x && p.y >= holes[i].y && p.x < holes[i].z && p.y < holes[i].w) return float4(0);
  float3 c = src(S, k, p), acc = k.invSum * hd(H, k, p);
  for (int t = 1; t <= k.radius; ++t) {
    float w = precise::exp(-float(t * t) * k.inv2s2) * k.invSum;
    int2 a = p - int2(0, t), b = p + int2(0, t);
    acc += w * ((hd(H, k, a) + (src(S, k, a) - c)) + (hd(H, k, b) + (src(S, k, b) - c)));
  }
  return float4(0.5 - acc * k.gain, 1);
}
)";

struct Params {
  int origin[2], size[2];
  float inv2s2, invSum, gain;
  int radius, holes, pad;
};

}  // namespace

namespace hfview {

bool Filter::init(id<MTLDevice> dev, MTLPixelFormat target, std::string& error) {
  device = dev;
  if (!dev) return error = "no Metal device", false;
  queue = [dev newCommandQueue];
  NSError* e = nil;
  MTLCompileOptions* o = [MTLCompileOptions new];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  o.fastMathEnabled = NO;
#pragma clang diagnostic pop
  id<MTLLibrary> lib = [dev newLibraryWithSource:kShader options:o error:&e];
  if (!lib) return error = e.localizedDescription.UTF8String, false;
  auto pipe = [&](NSString* fragment, MTLPixelFormat format) {
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"vs"];
    d.fragmentFunction = [lib newFunctionWithName:fragment];
    d.colorAttachments[0].pixelFormat = format;
    return [dev newRenderPipelineStateWithDescriptor:d error:&e];
  };
  // 32-bit float: the horizontal differences are small numbers that the gain multiplies.
  h_ = pipe(@"psH", MTLPixelFormatRGBA32Float);
  v_ = pipe(@"psV", target);
  if (!h_ || !v_) return error = e ? e.localizedDescription.UTF8String : "pipeline", false;
  return true;
}

bool Filter::encode(id<MTLCommandBuffer> cmd, id<MTLTexture> src, int ox, int oy, int w, int h, double sigma, double gain,
                    const std::vector<Hole>& holes, id<MTLTexture> dst) {
  if (!hd_ || int(hd_.width) != w || int(hd_.height) != h) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                 width:NSUInteger(w)
                                                                                height:NSUInteger(h)
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    hd_ = [device newTextureWithDescriptor:d];
    if (!hd_) return false;
  }
  // The engine's weights: float(exp(-t^2 / 2 sigma^2)) / their sum.
  sigma = std::max(sigma, 1e-3);
  const int r = std::max(1, int(std::ceil(3 * sigma)));
  double sum = 0;
  for (int t = 0; t <= r; ++t) {
    const float wt = float(std::exp(-.5 * t * t / (sigma * sigma)));
    sum += t ? 2 * wt : wt;
  }
  const int n = std::min<int>(int(holes.size()), 64);
  const Params p{{ox, oy}, {w, h}, float(.5 / (sigma * sigma)), float(1 / sum), float(gain), r, n, 0};
  std::vector<Hole> list(holes.begin(), holes.begin() + n);
  if (list.empty()) list.push_back({});
  for (int pass = 0; pass < 2; ++pass) {
    MTLRenderPassDescriptor* d = [MTLRenderPassDescriptor renderPassDescriptor];
    d.colorAttachments[0].texture = pass ? dst : hd_;
    d.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    d.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cmd renderCommandEncoderWithDescriptor:d];
    [e setRenderPipelineState:pass ? v_ : h_];
    [e setFragmentBytes:&p length:sizeof(p) atIndex:0];
    [e setFragmentTexture:src atIndex:0];
    if (pass) {
      [e setFragmentBytes:list.data() length:list.size() * sizeof(Hole) atIndex:1];
      [e setFragmentTexture:hd_ atIndex:1];
    }
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
  }
  return true;
}

}  // namespace hfview
