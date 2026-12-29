#pragma once
namespace hfview {
int runLens();                                // no arguments, or --lens
int lensSelfTest(int argc, char** argv);      // --lens-selftest <in.f32> <w> <h> <sigma> <gain> <out.f32>
int lensProbe();                              // --lens-probe: permissions and GPU, no pixels read
int runViewer(int argc, char** argv);         // --viewer [A] [B], or files opened from Finder
}  // namespace hfview
