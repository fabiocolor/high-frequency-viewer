// Test probe for the viewer's pipeline: finds the sequence the way the viewer
// does, reads one frame with the viewer's reader and writes its High frequency
// view (unclamped float32 RGB, top-down) for tests/test_viewer.py.
//
//   hfview_probe <frame-or-folder> <sigma> <gain> <out.f32>
// Prints: frames=<n> start=<i> width=<w> height=<h> first=<file>
//
//   hfview_probe --dustbuster <DustBuster+ window title> <frame>
// Prints, one per line: sides=<A|B>, input=<path>, output=<path> of that frame,
// as the viewer's --follow-dustbuster mode resolves them.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "adr/adr.h"
#include "dustbuster_project.h"
#include "image_io.h"
#include "sequence.h"

int dustbuster(const std::wstring& title, long long frame) {
  hfview::DustBusterTitle t;
  if (!hfview::parse_dustbuster_title(title, t)) {
    std::fprintf(stderr, "not a DustBuster+ project window title\n");
    return 1;
  }
  const hfview::Project p = hfview::read_dustbuster_project(t.project);
  if (!p.error.empty()) {
    std::fwprintf(stderr, L"%ls\n", p.error.c_str());
    return 1;
  }
  std::wstring sides;
  for (const auto& s : t.sides) sides += (sides.empty() ? L"" : L"|") + s;
  std::wprintf(L"sides=%ls\ninput=%ls\noutput=%ls\nrange=%lld-%lld\n", sides.c_str(),
               p.input.frame(frame).wstring().c_str(), p.output.frame(frame).wstring().c_str(), p.output.first,
               p.output.last);
  return 0;
}

int wmain(int argc, wchar_t** argv) {
  if (argc == 4 && std::wstring(argv[1]) == L"--dustbuster") return dustbuster(argv[2], _wtoll(argv[3]));
  if (argc != 5) {
    std::fprintf(stderr, "usage: hfview_probe <frame-or-folder> <sigma> <gain> <out.f32>\n");
    return 2;
  }
  hfview::Sequence seq;
  std::wstring error;
  if (!hfview::find_sequence(argv[1], seq, error)) {
    std::fwprintf(stderr, L"%ls\n", error.c_str());
    return 1;
  }
  try {
    const std::string file = seq.files[size_t(seq.start_index)].string();
    adrcli::Image img = adrcli::read_image(file);
    const int w = img.info.width, h = img.info.height, c = img.info.channels;
    std::vector<float> rgb(size_t(w) * h * 3);
    for (size_t p = 0; p < size_t(w) * h; ++p)
      for (int k = 0; k < 3; ++k) rgb[p * 3 + k] = img.pixels[p * c + (c >= 3 ? k : 0)];
    if (adr_high_frequency(rgb.data(), w, h, _wtof(argv[2]), _wtof(argv[3])) != 0) return 1;
    std::ofstream(argv[4], std::ios::binary).write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size() * 4));
    std::printf("frames=%zu start=%d width=%d height=%d first=%s\n", seq.files.size(), seq.start_index, w, h,
                seq.files.front().filename().string().c_str());
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  return 0;
}
