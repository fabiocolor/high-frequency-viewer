// The macOS and Linux file viewer's read path, for tests/test_viewer.py (Windows has its own probe).
//   hfview_probe <frame-or-folder> <sigma> <gain> <out.f32>
// Writes the unclamped view as float32 RGB, top-down, and prints
// frames=<n> start=<i> width=<w> height=<h> first=<file>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include "frames.h"

int main(int argc, char** argv) {
  std::setlocale(LC_CTYPE, "");
  if (argc != 5) {
    std::fprintf(stderr, "usage: hfview_probe <frame-or-folder> <sigma> <gain> <out.f32>\n");
    return 2;
  }
  hfview::Clip clip;
  std::wstring error;
  if (!hfview::find_sequence(std::filesystem::path(argv[1]).wstring(), clip.seq, error)) {
    std::fprintf(stderr, "%ls\n", error.c_str());
    return 1;
  }
  auto f = clip.frame(clip.seq.start_index);
  hfview::compute_view(*f, std::atof(argv[2]), std::atof(argv[3]));
  if (!f->error.empty()) {
    std::fprintf(stderr, "%s\n", f->error.c_str());
    return 1;
  }
  std::ofstream(argv[4], std::ios::binary).write(reinterpret_cast<const char*>(f->view.data()), std::streamsize(f->view.size() * 4));
  std::printf("frames=%zu start=%d width=%d height=%d first=%s\n", clip.seq.files.size(), clip.seq.start_index, f->w, f->h,
              clip.seq.files.front().filename().string().c_str());
  return 0;
}
