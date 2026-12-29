// The High frequency lens (lens.cpp): the view inside another program's viewer.
#pragma once
#include <windows.h>

namespace hfview {

int runLens(HINSTANCE inst, const wchar_t* recordPath = nullptr, int recordSeconds = 0);  // --lens [--record out.mp4 [--record-seconds N]]
int lensSelfTest(int argc, wchar_t** argv);  // --lens-selftest <in.f32> <w> <h> <sigma> <gain> <out.f32>
int lensProbe();                             // --lens-probe

}  // namespace hfview
