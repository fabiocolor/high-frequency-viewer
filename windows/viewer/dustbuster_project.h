// DustBuster+ 15 projects, read without touching the application: the window
// title names the project (.m2d, SQLite) and the side(s) on screen; the
// project's inputsequences table names the source (role=input) and result
// (role=output) sequences, relative to the project's .mmd folder.
//
// DustBuster+ holds the .m2d exclusively while it is open, so it is read from
// a copy, through the SQLite that ships with Windows (winsqlite3.dll).
#pragma once
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cwchar>
#include <filesystem>
#include <string>
#include <vector>

namespace hfview {

// "DIAMANT-Film DustBuster+ V15... - [DESTRUCTIVE] - <C:\...\x.dpx.m2d> Source|Output"
struct DustBusterTitle {
  std::wstring project;              // the .m2d path
  std::vector<std::wstring> sides;   // "Output" (A, result) and/or "Source" (B), left to right
};

inline bool parse_dustbuster_title(const std::wstring& title, DustBusterTitle& out) {
  if (title.rfind(L"DIAMANT-Film DustBuster+", 0) != 0) return false;
  const size_t open = title.find(L'<'), close = title.rfind(L'>');
  if (open == std::wstring::npos || close == std::wstring::npos || close < open) return false;
  out = DustBusterTitle();
  out.project = title.substr(open + 1, close - open - 1);
  std::wstring rest = title.substr(close + 1);
  size_t b = 0;
  while (b <= rest.size()) {
    size_t e = rest.find(L'|', b);
    if (e == std::wstring::npos) e = rest.size();
    std::wstring s = rest.substr(b, e - b);
    while (!s.empty() && s.front() == L' ') s.erase(s.begin());
    while (!s.empty() && s.back() == L' ') s.pop_back();
    if (s == L"Output" || s == L"Source") out.sides.push_back(s);
    b = e + 1;
  }
  return !out.project.empty();
}

// One sequence of the project: "original/name.#######.dpx[0001001-0001005]".
struct ProjectSequence {
  std::filesystem::path pattern;  // absolute, with the run of '#' still in it
  long long first = 0, last = -1;
  std::filesystem::path frame(long long n) const {
    std::wstring p = pattern.wstring();
    const size_t h = p.find(L'#');
    if (h == std::wstring::npos) return pattern;
    size_t len = 0;
    while (h + len < p.size() && p[h + len] == L'#') ++len;
    wchar_t digits[32];
    swprintf_s(digits, L"%0*lld", int(len), n);
    return std::filesystem::path(p.substr(0, h) + digits + p.substr(h + len));
  }
};

struct Project {
  ProjectSequence input, output;  // B (Source) and A (Output)
  std::wstring error;
};

inline bool parse_sequence_url(const std::filesystem::path& mmd, const std::wstring& url, ProjectSequence& out) {
  const size_t br = url.rfind(L'[');
  std::wstring rel = br == std::wstring::npos ? url : url.substr(0, br);
  if (br != std::wstring::npos) swscanf_s(url.c_str() + br, L"[%lld-%lld]", &out.first, &out.last);
  std::error_code ec;
  out.pattern = std::filesystem::weakly_canonical(mmd / std::filesystem::path(rel).make_preferred(), ec);
  if (ec) out.pattern = mmd / std::filesystem::path(rel).make_preferred();
  return !rel.empty();
}

inline std::wstring widen_utf8(const char* s) {
  if (!s || !*s) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
  if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
  return w;
}

inline Project read_dustbuster_project(const std::filesystem::path& m2d) {
  Project p;
  using Open = int(__stdcall*)(const char*, void**, int, const char*);
  using Prepare = int(__stdcall*)(void*, const char*, int, void**, const char**);
  using Step = int(__stdcall*)(void*);
  using Text = const unsigned char*(__stdcall*)(void*, int);
  using Fin = int(__stdcall*)(void*);
  using Close = int(__stdcall*)(void*);
  static HMODULE lib = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!lib) return p.error = L"winsqlite3.dll is not available", p;
  auto open = reinterpret_cast<Open>(GetProcAddress(lib, "sqlite3_open_v2"));
  auto prepare = reinterpret_cast<Prepare>(GetProcAddress(lib, "sqlite3_prepare_v2"));
  auto step = reinterpret_cast<Step>(GetProcAddress(lib, "sqlite3_step"));
  auto text = reinterpret_cast<Text>(GetProcAddress(lib, "sqlite3_column_text"));
  auto fin = reinterpret_cast<Fin>(GetProcAddress(lib, "sqlite3_finalize"));
  auto close = reinterpret_cast<Close>(GetProcAddress(lib, "sqlite3_close"));
  if (!open || !prepare || !step || !text || !fin || !close) return p.error = L"winsqlite3.dll is incomplete", p;

  // The application keeps the project locked: read a private copy.
  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  const std::filesystem::path copy = std::filesystem::path(tmp) / L"hfview-dustbuster-project.m2d";
  if (!CopyFileW(m2d.c_str(), copy.c_str(), FALSE)) return p.error = L"cannot read the project file", p;

  void* db = nullptr;
  const std::string u8 = [&] {
    const std::wstring w = copy.wstring();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
  }();
  if (open(u8.c_str(), &db, 0x00000001 /* SQLITE_OPEN_READONLY */, nullptr) != 0) {
    if (db) close(db);
    return p.error = L"cannot open the project database", p;
  }
  void* st = nullptr;
  bool haveIn = false, haveOut = false;
  if (prepare(db, "select url, sequenceDescription from inputsequences", -1, &st, nullptr) == 0) {
    const std::filesystem::path mmd = m2d.parent_path();
    while (step(st) == 100 /* SQLITE_ROW */) {
      const std::wstring url = widen_utf8(reinterpret_cast<const char*>(text(st, 0)));
      const std::wstring desc = L"|" + widen_utf8(reinterpret_cast<const char*>(text(st, 1))) + L"|";
      if (desc.find(L"|role=input|") != std::wstring::npos) haveIn = parse_sequence_url(mmd, url, p.input);
      else if (desc.find(L"|role=output|") != std::wstring::npos) haveOut = parse_sequence_url(mmd, url, p.output);
    }
    fin(st);
  }
  close(db);
  DeleteFileW(copy.c_str());
  if (!haveIn || !haveOut) p.error = L"the project names no input and output sequences";
  return p;
}

}  // namespace hfview
