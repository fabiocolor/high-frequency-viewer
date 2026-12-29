// Frame sequences on disk: a folder or one frame of it -> the frames of that
// sequence (name prefix + frame number + .dpx/.exr), in frame order.
#pragma once
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace hfview {

struct Sequence {
  std::vector<std::filesystem::path> files;
  std::vector<long long> numbers;  // frame number of each file (-1 if it has none)
  int start_index = 0;             // the frame that was opened
  std::wstring label() const {
    if (files.empty()) return {};
    const auto& f = files.front();
    std::wstring dir = f.parent_path().filename().wstring();
    if (files.size() == 1) return dir + L"\\" + f.filename().wstring();
    std::wstring name = f.stem().wstring();
    while (!name.empty() && std::iswdigit(name.back())) name.pop_back();
    return dir + L"\\" + name + L"[" + std::to_wstring(numbers.front()) + L"-" + std::to_wstring(numbers.back()) +
           L"]" + f.extension().wstring();
  }
};

inline std::wstring lower(std::wstring s) {
  for (auto& c : s) c = wchar_t(std::towlower(c));
  return s;
}

inline bool is_frame_file(const std::filesystem::path& p) {
  const std::wstring e = lower(p.extension().wstring());
  return e == L".dpx" || e == L".exr";
}

// Key of the sequence a file belongs to: its name without the trailing frame
// number, plus the extension. Returns the frame number through number.
inline std::wstring sequence_key(const std::filesystem::path& p, long long& number) {
  std::wstring stem = p.stem().wstring();
  size_t end = stem.size(), begin = end;
  while (begin > 0 && std::iswdigit(stem[begin - 1])) --begin;
  number = begin < end ? std::stoll(stem.substr(begin, std::min<size_t>(end - begin, 18))) : -1;
  return lower(stem.substr(0, begin) + L"|" + p.extension().wstring());
}

inline bool find_sequence(const std::wstring& input, Sequence& out, std::wstring& error) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path path(input);
  const bool isDir = fs::is_directory(path, ec);
  if (!isDir && !fs::is_regular_file(path, ec)) {
    error = L"Not found.";
    return false;
  }
  if (!isDir && !is_frame_file(path)) {
    error = L"Only DPX and OpenEXR frames are supported.";
    return false;
  }
  const fs::path dir = isDir ? path : path.parent_path();
  std::map<std::wstring, std::vector<std::pair<long long, fs::path>>> groups;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec) || !is_frame_file(it->path())) continue;
    long long n = -1;
    groups[sequence_key(it->path(), n)].push_back({n, it->path()});
  }
  if (groups.empty()) {
    error = L"No DPX or OpenEXR frames in this folder.";
    return false;
  }
  std::wstring key;
  if (isDir) {
    size_t best = 0;  // the largest sequence in the folder
    for (auto& [k, v] : groups)
      if (v.size() > best) best = v.size(), key = k;
  } else {
    long long n;
    key = sequence_key(path, n);
  }
  auto frames = groups[key];
  std::sort(frames.begin(), frames.end());
  out = Sequence();
  for (auto& [n, p] : frames) {
    if (!isDir && fs::equivalent(p, path, ec)) out.start_index = int(out.files.size());
    out.files.push_back(p);
    out.numbers.push_back(n);
  }
  return true;
}

}  // namespace hfview
