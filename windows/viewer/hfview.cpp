// High frequency view: a native Windows GPU overlay lens and DPX/OpenEXR
// viewer showing the Fabiocolor High frequency view (spec v1).
//
//   HighFrequencyView.exe              GPU overlay lens in the notification area:
//                                      Ctrl+Alt+Shift+H over any viewer (DustBuster+,
//                                      DIAMANT, Phoenix, Resolve, Nuke, Natron,
//                                      or any video player) shows the view there
//   HighFrequencyView.exe --lens       same as no arguments
//   HighFrequencyView.exe [A] [B]      exact code-value file viewer for DPX/EXR
//                                      frames or sequence folders
//   HighFrequencyView.exe --viewer     open the empty DPX/EXR file viewer
//   HighFrequencyView.exe --follow-dustbuster
//                                      companion pane of DustBuster+ 15 (disk files)
//
// Explorer opens it from "Open in High frequency view" on .dpx/.exr files and
// folders. It is the stand-alone companion of the Phoenix effect and the
// DustBuster+ route: the same engine function (adr_high_frequency), sigma in
// full-resolution source pixels (the view is computed at full resolution and
// only then scaled to the window), no LUT before or after.
//
// Keys: Left/Right or wheel = frame, Home/End, H = view on/off, C = compare
// mode (A, B, split, side by side), [ ] = sigma, - + = gain, 0 = defaults,
// O = open A, Shift+O = open B, F11 = full screen. Drop a frame or folder to
// open it as A (as B with Shift). Drag in split mode to move the divider.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <UIAutomation.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "adr/adr.h"
#include "image_io.h"
#include "dustbuster_project.h"
#include "lens.h"
#include "sequence.h"

namespace fs = std::filesystem;

namespace {

const wchar_t* const kAppName = L"High frequency view";
const double kSigmaDefault = 6, kGainDefault = 4;

enum Mode { ShowA = 0, ShowB = 1, Split = 2, SideBySide = 3 };
const wchar_t* const kModeNames[] = {L"A", L"B", L"Split", L"Side by side"};

struct Frame {
  int w = 0, h = 0;
  std::vector<float> rgb;   // code values, top-down
  std::vector<float> view;  // High frequency view of rgb (unclamped)
  double viewSigma = -1, viewGain = -1;
  std::wstring error;
  fs::path path;              // the file read, and its time, to notice a new render
  fs::file_time_type mtime{};
};

struct Clip {
  hfview::Sequence seq;
  std::vector<fs::path> alt;  // read instead where a frame file does not exist (follow mode)
  std::wstring side;          // "Source" or "Output" when following DustBuster+
  std::map<int, std::shared_ptr<Frame>> cache;  // by index
};

struct State {
  HWND hwnd = nullptr;
  Clip a, b;
  int index = 0;
  double sigma = kSigmaDefault, gain = kGainDefault;
  bool showView = true;
  Mode mode = ShowA;
  double divider = 0.5;
  bool dragging = false, dark = false, fullscreen = false;
  WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
  std::wstring settingsPath;
} g;

std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}
std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
  return w;
}

// ---- Settings: per user, %APPDATA%\Fabiocolor\High frequency view\settings.ini ----
void loadSettings() {
  PWSTR roaming = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming))) {
    fs::path dir = fs::path(roaming) / L"Fabiocolor" / kAppName;
    CoTaskMemFree(roaming);
    std::error_code ec;
    fs::create_directories(dir, ec);
    g.settingsPath = (dir / L"settings.ini").wstring();
  }
  if (g.settingsPath.empty()) return;
  wchar_t buf[64];
  auto get = [&](const wchar_t* key, double def) {
    GetPrivateProfileStringW(L"view", key, L"", buf, 64, g.settingsPath.c_str());
    return buf[0] ? _wtof(buf) : def;
  };
  g.sigma = std::clamp(get(L"sigma", kSigmaDefault), 0.5, 50.0);
  g.gain = std::clamp(get(L"gain", kGainDefault), 0.0, 20.0);
  g.mode = Mode(std::clamp(int(get(L"compare", Split)), 0, 3));
}
void saveSettings() {
  if (g.settingsPath.empty()) return;
  wchar_t buf[64];
  swprintf_s(buf, L"%.4g", g.sigma);
  WritePrivateProfileStringW(L"view", L"sigma", buf, g.settingsPath.c_str());
  swprintf_s(buf, L"%.4g", g.gain);
  WritePrivateProfileStringW(L"view", L"gain", buf, g.settingsPath.c_str());
  swprintf_s(buf, L"%d", int(g.mode));
  WritePrivateProfileStringW(L"view", L"compare", buf, g.settingsPath.c_str());
}

// ---- Theme: follow the Windows app theme (title bar and background) ----
bool systemUsesDarkTheme() {
  DWORD value = 1, size = sizeof(value);
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
  return value == 0;
}
void applyTheme(HWND hwnd) {
  g.dark = systemUsesDarkTheme();
  BOOL dark = g.dark;
  DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  InvalidateRect(hwnd, nullptr, TRUE);
}

// ---- Frames ----
fs::path pathOf(const Clip& clip, int index) {
  const fs::path& p = clip.seq.files[size_t(index)];
  std::error_code ec;
  if (size_t(index) < clip.alt.size() && !fs::exists(p, ec)) return clip.alt[size_t(index)];
  return p;
}

std::shared_ptr<Frame> frameOf(Clip& clip, int index) {
  if (clip.seq.files.empty()) return nullptr;
  index = std::clamp(index, 0, int(clip.seq.files.size()) - 1);
  auto it = clip.cache.find(index);
  if (it == clip.cache.end()) {
    auto f = std::make_shared<Frame>();
    f->path = pathOf(clip, index);
    std::error_code ec;
    f->mtime = fs::last_write_time(f->path, ec);
    try {
      adrcli::Image img = adrcli::read_image(narrow(f->path.wstring()));
      f->w = img.info.width;
      f->h = img.info.height;
      const int c = img.info.channels;
      f->rgb.resize(size_t(f->w) * f->h * 3);
      for (size_t p = 0; p < size_t(f->w) * f->h; ++p)
        for (int k = 0; k < 3; ++k) f->rgb[p * 3 + k] = img.pixels[p * c + (c >= 3 ? k : 0)];
    } catch (const std::exception& e) {
      f->error = widen(e.what());
    }
    if (clip.cache.size() > 6) clip.cache.clear();  // a few frames per clip are enough to step back and forth
    it = clip.cache.emplace(index, f).first;
  }
  Frame& f = *it->second;
  if (g.showView && f.error.empty() && (f.viewSigma != g.sigma || f.viewGain != g.gain)) {
    f.view = f.rgb;
    // Full-resolution source pixels: computed before any scaling for display.
    if (adr_high_frequency(f.view.data(), f.w, f.h, g.sigma, g.gain) != 0) f.error = L"out of memory";
    f.viewSigma = g.sigma;
    f.viewGain = g.gain;
  }
  return it->second;
}

int frameCount() {
  return int(std::max(g.a.seq.files.size(), g.b.seq.files.size()));
}

// 8-bit BGRA of a frame, clamped to 0..1 as a display does; no LUT.
std::vector<uint32_t> toBgra(const Frame& f) {
  const std::vector<float>& src = g.showView ? f.view : f.rgb;
  std::vector<uint32_t> out(size_t(f.w) * f.h);
  for (size_t p = 0; p < out.size(); ++p) {
    auto q = [&](int k) { return uint32_t(std::lround(std::clamp(src[p * 3 + k], 0.f, 1.f) * 255.f)); };
    out[p] = (q(0) << 16) | (q(1) << 8) | q(2) | 0xff000000u;
  }
  return out;
}

// Draws the part [sx0, sx1) of the frame's columns into dst (fitted rectangle for the whole frame).
void drawFrame(HDC dc, const Frame& f, const RECT& fit, double sx0, double sx1) {
  if (f.w <= 0) return;
  std::vector<uint32_t> px = toBgra(f);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = f.w;
  bi.bmiHeader.biHeight = -f.h;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  const int c0 = int(std::lround(sx0 * f.w)), c1 = int(std::lround(sx1 * f.w));
  const int fw = fit.right - fit.left;
  const int d0 = fit.left + int(std::lround(sx0 * fw)), d1 = fit.left + int(std::lround(sx1 * fw));
  if (c1 <= c0 || d1 <= d0) return;
  SetStretchBltMode(dc, HALFTONE);
  SetBrushOrgEx(dc, 0, 0, nullptr);
  StretchDIBits(dc, d0, fit.top, d1 - d0, fit.bottom - fit.top, c0, 0, c1 - c0, f.h, px.data(), &bi, DIB_RGB_COLORS,
                SRCCOPY);
}

RECT fitRect(const RECT& area, int w, int h) {
  RECT r = area;
  const double aw = area.right - area.left, ah = area.bottom - area.top;
  if (w <= 0 || h <= 0 || aw <= 0 || ah <= 0) return r;
  const double s = std::min(aw / w, ah / h);
  const int dw = int(w * s), dh = int(h * s);
  r.left = area.left + int((aw - dw) / 2);
  r.top = area.top + int((ah - dh) / 2);
  r.right = r.left + dw;
  r.bottom = r.top + dh;
  return r;
}

// ---- Follow DustBuster+ (no hooks: window title, UI Automation, a copy of the project file) ----
struct Follow {
  bool on = false;
  HWND app = nullptr;
  std::wstring title, project, status;
  std::vector<std::wstring> sides;
  hfview::Project proj;
  long long frame = LLONG_MIN;
  IUIAutomation* uia = nullptr;
  IUIAutomationElement* spin = nullptr;  // DustBuster+'s current-frame box (the only QSpinBox)
  IUIAutomationElement* split = nullptr;  // its "Splitscreen" and "SideBySide Horizontal" buttons
  IUIAutomationElement* side = nullptr;
  ULONGLONG nextFind = 0;
} fol;

void updateTitle() {
  std::wstring t = kAppName;
  auto name = [](const Clip& c) {
    if (c.seq.files.empty()) return std::wstring();
    return c.side.empty() ? c.seq.label() : c.side + L" (" + c.seq.label() + L")";
  };
  if (!g.a.seq.files.empty()) {
    t = name(g.a);
    if (!g.b.seq.files.empty()) t += L"  |  " + name(g.b);
    wchar_t buf[200];
    const auto& files = g.a.seq.files.empty() ? g.b.seq.files : g.a.seq.files;
    const int n = int(files.size());
    swprintf_s(buf, L"  -  frame %d/%d  -  %s sigma %.3g gain %.3g", std::min(g.index, n - 1) + 1, n,
               g.showView ? L"High frequency" : L"Original", g.sigma, g.gain);
    t += buf;
    if (!g.b.seq.files.empty()) t += std::wstring(L"  -  ") + kModeNames[g.mode];
    if (fol.on) t += L"  -  following DustBuster+";
    t += std::wstring(L"  -  ") + kAppName;
  }
  SetWindowTextW(g.hwnd, t.c_str());
}

void paint(HWND hwnd) {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(hwnd, &ps);
  RECT client;
  GetClientRect(hwnd, &client);
  // Double-buffered to avoid flicker while stepping or dragging.
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bmp = CreateCompatibleBitmap(dc, client.right, client.bottom);
  HGDIOBJ old = SelectObject(mem, bmp);
  HBRUSH bg = CreateSolidBrush(g.dark ? RGB(32, 32, 32) : RGB(243, 243, 243));
  FillRect(mem, &client, bg);
  DeleteObject(bg);
  SetBkMode(mem, TRANSPARENT);
  SetTextColor(mem, g.dark ? RGB(220, 220, 220) : RGB(40, 40, 40));
  HFONT font = CreateFontW(-MulDiv(10, GetDeviceCaps(dc, LOGPIXELSY), 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                           0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  HGDIOBJ oldFont = SelectObject(mem, font);

  if (g.a.seq.files.empty() && g.b.seq.files.empty() && fol.on) {
    RECT r = client;
    r.top = (client.bottom - client.top) / 2 - 20;
    DrawTextW(mem, fol.status.c_str(), -1, &r, DT_CENTER | DT_WORDBREAK);
  } else if (g.a.seq.files.empty() && g.b.seq.files.empty()) {
    const wchar_t* msg =
        L"Drop a DPX or EXR frame or a sequence folder here, or press O.\n"
        L"Shift + drop (or Shift+O) opens a second one to compare.\n\n"
        L"H view on/off   C compare mode   [ ] sigma   - + gain   0 defaults   F11 full screen";
    RECT r = client;
    r.top = (client.bottom - client.top) / 2 - 40;
    DrawTextW(mem, msg, -1, &r, DT_CENTER | DT_WORDBREAK);
  } else {
    const bool hasB = !g.b.seq.files.empty();
    const Mode mode = hasB ? g.mode : ShowA;
    auto fa = frameOf(g.a.seq.files.empty() ? g.b : g.a, g.index);
    std::shared_ptr<Frame> fb = hasB ? frameOf(g.b, g.index) : nullptr;
    auto showError = [&](const Frame& f, const RECT& r) {
      RECT rr = r;
      DrawTextW(mem, f.error.c_str(), -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };
    if (mode == SideBySide && fa && fb) {
      RECT left = client, right = client;
      left.right = client.right / 2 - 2;
      right.left = client.right / 2 + 2;
      for (auto [f, r] : {std::pair{fa, left}, std::pair{fb, right}}) {
        if (!f->error.empty()) showError(*f, r);
        else drawFrame(mem, *f, fitRect(r, f->w, f->h), 0, 1);
      }
    } else if (mode == Split && fa && fb) {
      const Frame& ref = fa->error.empty() ? *fa : *fb;
      RECT fit = fitRect(client, ref.w, ref.h);
      if (!fa->error.empty() || !fb->error.empty()) showError(fa->error.empty() ? *fb : *fa, client);
      else {
        drawFrame(mem, *fa, fit, 0, g.divider);
        drawFrame(mem, *fb, fit, g.divider, 1);
        const int x = fit.left + int(std::lround(g.divider * (fit.right - fit.left)));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 170, 0));
        HGDIOBJ op = SelectObject(mem, pen);
        MoveToEx(mem, x, fit.top, nullptr);
        LineTo(mem, x, fit.bottom);
        SelectObject(mem, op);
        DeleteObject(pen);
        RECT la{fit.left + 8, fit.top + 6, x - 8, fit.top + 40}, lb{x + 8, fit.top + 6, fit.right - 8, fit.top + 40};
        DrawTextW(mem, g.a.side.empty() ? L"A" : g.a.side.c_str(), -1, &la, DT_LEFT | DT_SINGLELINE);
        DrawTextW(mem, g.b.side.empty() ? L"B" : g.b.side.c_str(), -1, &lb, DT_RIGHT | DT_SINGLELINE);
      }
    } else {
      auto f = (mode == ShowB && fb) ? fb : fa;
      if (!f->error.empty()) showError(*f, client);
      else drawFrame(mem, *f, fitRect(client, f->w, f->h), 0, 1);
    }
  }
  BitBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
  SelectObject(mem, oldFont);
  DeleteObject(font);
  SelectObject(mem, old);
  DeleteObject(bmp);
  DeleteDC(mem);
  EndPaint(hwnd, &ps);
}

void refresh() {
  updateTitle();
  InvalidateRect(g.hwnd, nullptr, FALSE);
}

bool openPath(const std::wstring& path, bool asB) {
  hfview::Sequence seq;
  std::wstring error;
  if (!hfview::find_sequence(path, seq, error)) {
    MessageBoxW(g.hwnd, (path + L"\n\n" + error).c_str(), kAppName, MB_ICONWARNING);
    return false;
  }
  Clip& c = asB ? g.b : g.a;
  c.seq = seq;
  c.cache.clear();
  if (!asB) g.index = seq.start_index;
  g.index = std::clamp(g.index, 0, std::max(0, frameCount() - 1));
  if (asB && g.mode == ShowA) g.mode = Split;
  SHAddToRecentDocs(SHARD_PATHW, path.c_str());
  refresh();
  return true;
}

void openDialog(bool asB) {
  IFileOpenDialog* dlg = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
  COMDLG_FILTERSPEC types[] = {{L"DPX and OpenEXR", L"*.dpx;*.exr"}, {L"All files", L"*.*"}};
  dlg->SetFileTypes(2, types);
  dlg->SetTitle(asB ? L"Open B (compare)" : L"Open A");
  if (SUCCEEDED(dlg->Show(g.hwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item))) {
      PWSTR p = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
        openPath(p, asB);
        CoTaskMemFree(p);
      }
      item->Release();
    }
  }
  dlg->Release();
}

void toggleFullscreen(HWND hwnd) {
  const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
  if (!g.fullscreen) {
    MONITORINFO mi{sizeof(mi)};
    GetWindowPlacement(hwnd, &g.placement);
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
    SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  } else {
    SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
    SetWindowPlacement(hwnd, &g.placement);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
  }
  g.fullscreen = !g.fullscreen;
}

// ---- Follow DustBuster+ ----
HWND findDustBuster() {
  HWND found = nullptr;
  EnumWindows(
      [](HWND h, LPARAM lp) -> BOOL {
        wchar_t t[1024];
        if (IsWindowVisible(h) && GetWindowTextW(h, t, 1024) && !wcsncmp(t, L"DIAMANT-Film DustBuster+", 24) &&
            wcschr(t, L'<')) {
          *reinterpret_cast<HWND*>(lp) = h;
          return FALSE;
        }
        return TRUE;
      },
      LPARAM(&found));
  return found;
}

std::wstring windowText(HWND h) {
  const int n = GetWindowTextLengthW(h);
  std::wstring s(size_t(n) + 1, L'\0');
  s.resize(size_t(GetWindowTextW(h, s.data(), n + 1)));
  return s;
}

void dropSpin() {
  for (IUIAutomationElement** e : {&fol.spin, &fol.split, &fol.side}) {
    if (*e) (*e)->Release();
    *e = nullptr;
  }
}

IUIAutomationElement* findIn(IUIAutomationElement* root, PROPERTYID property, const wchar_t* value) {
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_BSTR;
  v.bstrVal = SysAllocString(value);
  IUIAutomationCondition* c = nullptr;
  IUIAutomationElement* found = nullptr;
  if (SUCCEEDED(fol.uia->CreatePropertyCondition(property, v, &c)) && c) {
    root->FindFirst(TreeScope_Descendants, c, &found);
    c->Release();
  }
  VariantClear(&v);
  return found;
}

bool toggledOn(IUIAutomationElement* e) {
  VARIANT v;
  VariantInit(&v);
  const bool on = e && SUCCEEDED(e->GetCurrentPropertyValue(UIA_ToggleToggleStatePropertyId, &v)) && v.vt == VT_I4 &&
                  v.lVal == ToggleState_On;
  VariantClear(&v);
  return on;
}

// DustBuster+'s current frame number, read through UI Automation.
long long readDustBusterFrame() {
  if (!fol.uia || !fol.app) return LLONG_MIN;
  if (!fol.spin && GetTickCount64() >= fol.nextFind) {
    fol.nextFind = GetTickCount64() + 3000;  // searching the whole window is slow; not on every tick
    IUIAutomationElement* root = nullptr;
    if (SUCCEEDED(fol.uia->ElementFromHandle(fol.app, &root)) && root) {
      dropSpin();
      fol.spin = findIn(root, UIA_ClassNamePropertyId, L"QSpinBox");
      fol.split = findIn(root, UIA_NamePropertyId, L"Splitscreen");
      fol.side = findIn(root, UIA_NamePropertyId, L"SideBySide Horizontal");
      root->Release();
    }
  }
  if (!fol.spin) return LLONG_MIN;
  VARIANT v;
  VariantInit(&v);
  long long n = LLONG_MIN;
  if (SUCCEEDED(fol.spin->GetCurrentPropertyValue(UIA_ValueValuePropertyId, &v)) && v.vt == VT_BSTR && v.bstrVal &&
      *v.bstrVal)
    n = _wtoll(v.bstrVal);
  else
    dropSpin();
  VariantClear(&v);
  return n;
}

void setFollowClip(Clip& c, const std::wstring& side) {
  const bool source = side == L"Source";
  const hfview::ProjectSequence& s = source ? fol.proj.input : fol.proj.output;
  const hfview::ProjectSequence& other = source ? fol.proj.output : fol.proj.input;
  c = Clip();
  c.side = side;
  // A source frame DustBuster+ has not backed up yet is still the file in place, and an
  // output frame not rendered yet is still the source: read the other file then.
  for (long long n = s.first; n <= s.last; ++n) {
    c.seq.files.push_back(s.frame(n));
    c.seq.numbers.push_back(n);
    c.alt.push_back(other.frame(n));
  }
}

void followTick() {
  bool changed = false;
  const HWND app = findDustBuster();
  if (app != fol.app) {
    dropSpin();
    fol.nextFind = 0;
    fol.app = app;
    fol.title.clear();
    changed = true;
  }
  if (!app) {
    if (!g.a.seq.files.empty() || !g.b.seq.files.empty()) g.a = Clip(), g.b = Clip();
    fol.project.clear();
    fol.sides.clear();
    fol.status = L"Waiting for DustBuster+ with a project open...";
    if (changed) refresh();
    return;
  }
  const std::wstring t = windowText(app);
  if (t != fol.title) {
    fol.title = t;
    hfview::DustBusterTitle dt;
    if (hfview::parse_dustbuster_title(t, dt)) {
      if (dt.project != fol.project) {
        fol.project = dt.project;
        fol.proj = hfview::read_dustbuster_project(dt.project);
        fol.sides.clear();
        fol.status = fol.proj.error.empty() ? L"" : dt.project + L"\n\n" + fol.proj.error;
      }
      if (fol.proj.error.empty() && dt.sides != fol.sides && !dt.sides.empty()) {
        fol.sides = dt.sides;
        setFollowClip(g.a, fol.sides[0]);
        if (fol.sides.size() > 1) {
          setFollowClip(g.b, fol.sides[1]);
          if (g.mode == ShowA || g.mode == ShowB) g.mode = Split;
        } else {
          g.b = Clip();
        }
      }
      if (!fol.proj.error.empty()) g.a = Clip(), g.b = Clip();
      changed = true;
    }
  }
  const long long n = readDustBusterFrame();
  if (n != LLONG_MIN && n != fol.frame) fol.frame = n, changed = true;
  // Both sides on screen: split screen or side by side, as DustBuster+ shows them.
  if (!g.b.seq.files.empty()) {
    const Mode m = toggledOn(fol.side) ? SideBySide : toggledOn(fol.split) ? Split : g.mode;
    if (m != g.mode) g.mode = m, changed = true;
  }
  if (fol.frame != LLONG_MIN && !g.a.seq.numbers.empty()) {
    const int index = int(std::clamp<long long>(fol.frame - g.a.seq.numbers.front(), 0, frameCount() - 1));
    if (index != g.index) g.index = index, changed = true;
  }
  // A render writes the frames again: reload the frame on screen when its file changes.
  for (Clip* c : {&g.a, &g.b}) {
    auto it = c->cache.find(g.index);
    if (it == c->cache.end()) continue;
    std::error_code ec;
    const fs::path p = pathOf(*c, g.index);
    if (p != it->second->path || fs::last_write_time(p, ec) != it->second->mtime) c->cache.erase(it), changed = true;
  }
  if (changed) refresh();
}

void startFollowing(HWND hwnd) {
  fol.on = true;
  fol.status = L"Waiting for DustBuster+ with a project open...";
  CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                   reinterpret_cast<void**>(&fol.uia));
  SetTimer(hwnd, 1, 150, nullptr);
  followTick();
}

void step(int delta) {
  const int n = frameCount();
  if (n <= 0) return;
  g.index = std::clamp(g.index + delta, 0, n - 1);
  refresh();
}

double splitFromX(HWND hwnd, int x) {
  RECT client;
  GetClientRect(hwnd, &client);
  const Clip& c = g.a.seq.files.empty() ? g.b : g.a;
  auto f = frameOf(const_cast<Clip&>(c), g.index);
  RECT fit = f ? fitRect(client, f->w, f->h) : client;
  const double w = std::max<LONG>(1, fit.right - fit.left);
  return std::clamp((x - fit.left) / w, 0.0, 1.0);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_PAINT: paint(hwnd); return 0;
    case WM_TIMER: if (fol.on) followTick(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_SETTINGCHANGE:
      if (lp && !lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet")) applyTheme(hwnd);
      return 0;
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_DROPFILES: {
      HDROP drop = reinterpret_cast<HDROP>(wp);
      const bool shift = GetKeyState(VK_SHIFT) < 0;
      const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      for (UINT i = 0; i < n && i < 2; ++i) {
        wchar_t p[MAX_PATH * 4];
        DragQueryFileW(drop, i, p, UINT(std::size(p)));
        openPath(p, shift || i == 1);
      }
      DragFinish(drop);
      return 0;
    }
    case WM_MOUSEWHEEL: step(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1); return 0;
    case WM_LBUTTONDOWN:
      if (!g.b.seq.files.empty() && g.mode == Split) {
        g.dragging = true;
        SetCapture(hwnd);
        g.divider = splitFromX(hwnd, GET_X_LPARAM(lp));
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_MOUSEMOVE:
      if (g.dragging) {
        g.divider = splitFromX(hwnd, GET_X_LPARAM(lp));
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_LBUTTONUP:
      g.dragging = false;
      ReleaseCapture();
      return 0;
    case WM_KEYDOWN: {
      const bool shift = GetKeyState(VK_SHIFT) < 0;
      switch (wp) {
        case VK_LEFT: step(shift ? -10 : -1); return 0;
        case VK_RIGHT: step(shift ? 10 : 1); return 0;
        case VK_HOME: step(-frameCount()); return 0;
        case VK_END: step(frameCount()); return 0;
        case VK_F11: toggleFullscreen(hwnd); return 0;
        case VK_ESCAPE: if (g.fullscreen) toggleFullscreen(hwnd); return 0;
        case 'H': g.showView = !g.showView; refresh(); return 0;
        case 'C': g.mode = Mode((g.mode + 1) % 4); saveSettings(); refresh(); return 0;
        case 'O': openDialog(shift); return 0;
        case VK_OEM_4: g.sigma = std::max(0.5, g.sigma / 1.25); saveSettings(); refresh(); return 0;   // [
        case VK_OEM_6: g.sigma = std::min(50.0, g.sigma * 1.25); saveSettings(); refresh(); return 0;  // ]
        case VK_OEM_MINUS: case VK_SUBTRACT: g.gain = std::max(0.0, g.gain - 1); saveSettings(); refresh(); return 0;
        case VK_OEM_PLUS: case VK_ADD: g.gain = std::min(20.0, g.gain + 1); saveSettings(); refresh(); return 0;
        case '0': g.sigma = kSigmaDefault; g.gain = kGainDefault; saveSettings(); refresh(); return 0;
      }
      break;
    }
    case WM_DESTROY:
      saveSettings();
      dropSpin();
      if (fol.uia) fol.uia->Release(), fol.uia = nullptr;
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  SetCurrentProcessExplicitAppUserModelID(L"Fabiocolor.HighFrequencyView");
  {
    int n = 0;
    LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &n);
    int lens = -1;
    const wchar_t* recordPath = nullptr;
    int recordSeconds = 0;
    bool wantLens = (n <= 1);
    for (int i = 1; i < n; ++i) {
      if (!lstrcmpiW(args[i], L"--lens")) wantLens = true;
      else if (!lstrcmpiW(args[i], L"--record") && i + 1 < n) {
        wantLens = true;
        recordPath = args[++i];
      } else if (!lstrcmpiW(args[i], L"--record-seconds") && i + 1 < n) {
        recordSeconds = _wtoi(args[++i]);
      }
    }
    if (n > 1 && !lstrcmpiW(args[1], L"--lens-selftest")) lens = hfview::lensSelfTest(n, args);
    else if (n > 1 && !lstrcmpiW(args[1], L"--lens-probe")) lens = hfview::lensProbe();
    else if (wantLens) lens = hfview::runLens(inst, recordPath, recordSeconds);
    LocalFree(args);
    if (lens >= 0) {
      CoUninitialize();
      return lens;
    }
  }
  loadSettings();

  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = wndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.lpszClassName = L"FabiocolorHighFrequencyView";
  RegisterClassExW(&wc);
  g.hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                           CW_USEDEFAULT, 1280, 800, nullptr, nullptr, inst, nullptr);
  applyTheme(g.hwnd);
  ShowWindow(g.hwnd, show);
  UpdateWindow(g.hwnd);

  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argc > 1 && !lstrcmpiW(argv[1], L"--follow-dustbuster")) startFollowing(g.hwnd);
  else if (argc > 1 && !lstrcmpiW(argv[1], L"--viewer")) {
    for (int i = 2; i < argc && i < 4; ++i) openPath(argv[i], i == 3);
  } else
    for (int i = 1; i < argc && i < 3; ++i) openPath(argv[i], i == 2);
  LocalFree(argv);
  updateTitle();

  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  CoUninitialize();
  return 0;
}
