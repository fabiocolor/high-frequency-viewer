// DPX/EXR frames for the file viewer on macOS and Linux: reads a frame's code values,
// computes the High frequency view at full resolution and converts it for display.
// The Windows viewer (windows/viewer/hfview.cpp) does the same in its own code.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../windows/viewer/sequence.h"
#include "adr/adr.h"
#include "image_io.h"

namespace hfview {

const double kSigmaDefault = 6, kGainDefault = 4;
inline double clampSigma(double s) { return std::clamp(s, 0.5, 50.0); }
inline double clampGain(double g) { return std::clamp(g, 0.0, 20.0); }

struct Frame {
  int w = 0, h = 0;
  std::vector<float> rgb;   // code values, top-down
  std::vector<float> view;  // High frequency view of rgb (unclamped)
  double viewSigma = -1, viewGain = -1;
  std::string error;
};

inline Frame read_frame(const std::string& path) {
  Frame f;
  try {
    const adrcli::Image img = adrcli::read_image(path);
    const int c = img.info.channels;
    f.w = img.info.width, f.h = img.info.height;
    f.rgb.resize(size_t(f.w) * f.h * 3);
    for (size_t p = 0; p < size_t(f.w) * f.h; ++p)
      for (int k = 0; k < 3; ++k) f.rgb[p * 3 + k] = img.pixels[p * c + (c >= 3 ? k : 0)];
  } catch (const std::exception& e) {
    f.error = e.what();
  }
  return f;
}

// Full-resolution source pixels: computed before any scaling for display.
inline void compute_view(Frame& f, double sigma, double gain) {
  if (!f.error.empty() || (f.viewSigma == sigma && f.viewGain == gain)) return;
  f.view = f.rgb;
  if (adr_high_frequency(f.view.data(), f.w, f.h, sigma, gain) != 0) f.error = "out of memory";
  f.viewSigma = sigma, f.viewGain = gain;
}

// 8-bit BGRX, clamped to 0..1 as a display does; no LUT.
inline std::vector<uint32_t> to_bgra(const Frame& f, bool view) {
  const std::vector<float>& src = view ? f.view : f.rgb;
  std::vector<uint32_t> out(size_t(f.w) * f.h);
  for (size_t p = 0; p < out.size(); ++p) {
    auto q = [&](int k) { return uint32_t(std::lround(std::clamp(src[p * 3 + k], 0.f, 1.f) * 255.f)); };
    out[p] = (q(0) << 16) | (q(1) << 8) | q(2) | 0xff000000u;
  }
  return out;
}

struct Clip {
  Sequence seq;
  std::map<int, std::shared_ptr<Frame>> cache;  // by index

  bool empty() const { return seq.files.empty(); }
  std::shared_ptr<Frame> frame(int index) {
    if (empty()) return nullptr;
    index = std::clamp(index, 0, int(seq.files.size()) - 1);
    auto it = cache.find(index);
    if (it == cache.end()) {
      if (cache.size() > 6) cache.clear();  // a few frames per clip are enough to step back and forth
      it = cache.emplace(index, std::make_shared<Frame>(read_frame(seq.files[size_t(index)].string()))).first;
    }
    return it->second;
  }
};

}  // namespace hfview
