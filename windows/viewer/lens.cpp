// High frequency lens: the High frequency view (spec v1) inside another
// program's own viewer, display only.
//
//   HighFrequencyView.exe --lens
//
// Runs in the notification area. Ctrl+Alt+Shift+H with the pointer over a
// program's viewer (DustBuster+ / DIAMANT, Phoenix, Resolve, Nuke, Natron, or
// any video player) puts the view over that viewer: the lens reads the pixels
// the program shows there, filters them on the GPU and draws the result in a
// window that covers exactly the viewer, follows it, belongs to the program's
// window and lets every click, pen stroke and key through. The program keeps
// working as before; whatever it shows (A, B, split screen, side by side, an
// unrendered repair) is shown in the view. Nothing is read from or written to
// the program, its project, its media or its renders, and no code runs inside
// it: screen capture (DXGI desktop duplication), a top window excluded from
// capture, UI Automation to find the viewer and, in DustBuster+, its zoom.
//
// The picture is what the screen shows: 8-bit, after the program's zoom and
// any display LUT it has on. Sigma stays in source pixels where the zoom is
// known (DustBuster+: read from its zoom button); elsewhere it is in screen
// pixels. For code values at full precision use the built-in DPX/EXR file
// viewer.
//
// Default hotkeys use Ctrl+Alt+Shift so they do not conflict with default
// shortcuts in Resolve, Phoenix, DustBuster+ / DIAMANT, Nuke, Natron or Windows:
//   Ctrl+Alt+Shift+H on/off   Ctrl+Alt+Shift+[ ] sigma
//   Ctrl+Alt+Shift+- = gain   Ctrl+Alt+Shift+0 defaults
//
//   --lens-selftest <in.f32> <w> <h> <sigma> <gain> <out.f32>
//       runs the lens's GPU filter on a float RGB picture (tests/test_lens.py)
//   --lens-probe
//       reports whether screen capture is available in this session; no pixels kept
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lens.h"

using Microsoft::WRL::ComPtr;

namespace {

const double kSigmaDefault = 6, kGainDefault = 4;
const double kMaxScreenSigma = 100;  // 300 samples each way; beyond that the view stops being interactive

// The engine's two passes (third_party/adr-engine finish.cpp: high_frequency), as pixel
// shaders. Both accumulate weighted differences from the centre pixel, so a flat area is
// exactly 0.5. Edges clamp to the region, as the spec clamps to the picture.
const char kShader[] = R"(
Texture2D<float4> Src : register(t0);
Texture2D<float4> Hd : register(t1);
cbuffer Params : register(b0) {
  int2 origin;   // the region's top-left pixel in Src
  int2 size;     // the region's size
  float inv2s2;  // 1 / (2 sigma^2)
  float invSum;  // 1 / sum of the weights over -r..r
  float gain;
  int radius;
};
float4 vs(uint id : SV_VertexID) : SV_Position {
  float2 p = float2((id << 1) & 2, id & 2);
  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 src(int2 p) { return Src.Load(int3(origin + clamp(p, int2(0, 0), size - 1), 0)).rgb; }
float3 hd(int2 p) { return Hd.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb; }  // the edge row repeats
float4 psH(float4 pos : SV_Position) : SV_Target {
  int2 p = int2(pos.xy);
  float3 c = src(p);
  float3 acc = 0;
  [loop] for (int t = 1; t <= radius; ++t) {
    float w = exp(-float(t * t) * inv2s2) * invSum;
    acc += w * ((src(p - int2(t, 0)) - c) + (src(p + int2(t, 0)) - c));
  }
  return float4(acc, 1);
}
float4 psV(float4 pos : SV_Position) : SV_Target {
  int2 p = int2(pos.xy);
  float3 c = src(p);
  float3 acc = invSum * hd(p);
  [loop] for (int t = 1; t <= radius; ++t) {
    float w = exp(-float(t * t) * inv2s2) * invSum;
    int2 a = p - int2(0, t), b = p + int2(0, t);
    acc += w * ((hd(a) + (src(a) - c)) + (hd(b) + (src(b) - c)));
  }
  return float4(0.5 - acc * gain, 1);
}
)";

struct Params {
  int origin[2], size[2];
  float inv2s2, invSum, gain;
  int radius;
};

struct Gpu {
  ComPtr<ID3D11Device> dev;
  ComPtr<ID3D11DeviceContext> ctx;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> psH, psV;
  ComPtr<ID3D11Buffer> cb;
  ComPtr<ID3D11Texture2D> hd;
  ComPtr<ID3D11RenderTargetView> hdRtv;
  ComPtr<ID3D11ShaderResourceView> hdSrv;
  int hdW = 0, hdH = 0;
  std::string error;
};

bool fail(Gpu& g, const char* what, HRESULT hr) {
  char buf[160];
  std::snprintf(buf, sizeof(buf), "%s (0x%08lx)", what, static_cast<unsigned long>(hr));
  g.error = buf;
  return false;
}

// adapter: the one driving the monitor to capture, or null for any (hardware, then software).
bool gpuInit(Gpu& g, IDXGIAdapter* adapter) {
  g = Gpu();
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
  HRESULT hr = E_FAIL;
  if (adapter) {
    hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx);
  } else {
    for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
      hr = D3D11CreateDevice(nullptr, type, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx);
      if (SUCCEEDED(hr)) break;
    }
  }
  if (FAILED(hr)) return fail(g, "no Direct3D 11 device", hr);

  auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& blob) {
    ComPtr<ID3DBlob> log;
    const HRESULT r = D3DCompile(kShader, sizeof(kShader) - 1, "lens", nullptr, nullptr, entry, target,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &blob, &log);
    if (FAILED(r)) g.error = log ? std::string(static_cast<const char*>(log->GetBufferPointer()), log->GetBufferSize()) : "shader";
    return SUCCEEDED(r);
  };
  ComPtr<ID3DBlob> v, h, w;
  if (!compile("vs", "vs_5_0", v) || !compile("psH", "ps_5_0", h) || !compile("psV", "ps_5_0", w)) return false;
  if (FAILED(hr = g.dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g.vs)) ||
      FAILED(hr = g.dev->CreatePixelShader(h->GetBufferPointer(), h->GetBufferSize(), nullptr, &g.psH)) ||
      FAILED(hr = g.dev->CreatePixelShader(w->GetBufferPointer(), w->GetBufferSize(), nullptr, &g.psV)))
    return fail(g, "shader", hr);
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(Params);
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(hr = g.dev->CreateBuffer(&bd, nullptr, &g.cb))) return fail(g, "buffer", hr);
  return true;
}

bool makeTexture(Gpu& g, int w, int h, DXGI_FORMAT format, UINT bind, const void* pixels, UINT pitch,
                 ComPtr<ID3D11Texture2D>& tex) {
  D3D11_TEXTURE2D_DESC td{};
  td.Width = UINT(w), td.Height = UINT(h), td.MipLevels = 1, td.ArraySize = 1;
  td.Format = format;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = bind;
  D3D11_SUBRESOURCE_DATA sd{pixels, pitch, 0};
  const HRESULT hr = g.dev->CreateTexture2D(&td, pixels ? &sd : nullptr, &tex);
  return SUCCEEDED(hr) || fail(g, "texture", hr);
}

// The view of the w x h region of src at (ox, oy), drawn into dst (w x h). sigma in src pixels.
bool gpuFilter(Gpu& g, ID3D11ShaderResourceView* src, int ox, int oy, int w, int h, double sigma, double gain,
               ID3D11RenderTargetView* dst) {
  if (g.hdW != w || g.hdH != h) {
    g.hdRtv.Reset(), g.hdSrv.Reset(), g.hd.Reset();
    // 32-bit float: the horizontal differences are small numbers that the gain multiplies.
    if (!makeTexture(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                     nullptr, 0, g.hd))
      return false;
    g.dev->CreateRenderTargetView(g.hd.Get(), nullptr, &g.hdRtv);
    g.dev->CreateShaderResourceView(g.hd.Get(), nullptr, &g.hdSrv);
    g.hdW = w, g.hdH = h;
  }
  // The engine's weights: float(exp(-t^2 / 2 sigma^2)) / their sum.
  sigma = std::max(sigma, 1e-3);
  const int r = std::max(1, int(std::ceil(3 * sigma)));
  double sum = 0;
  for (int t = 0; t <= r; ++t) {
    const float wt = float(std::exp(-.5 * t * t / (sigma * sigma)));
    sum += t ? 2 * wt : wt;
  }
  const Params p{{ox, oy}, {w, h}, float(.5 / (sigma * sigma)), float(1 / sum), float(gain), r};
  g.ctx->UpdateSubresource(g.cb.Get(), 0, nullptr, &p, 0, 0);

  const D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
  ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
  g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g.ctx->IASetInputLayout(nullptr);
  g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
  g.ctx->PSSetConstantBuffers(0, 1, g.cb.GetAddressOf());
  g.ctx->RSSetViewports(1, &vp);

  g.ctx->PSSetShaderResources(0, 2, none);
  g.ctx->OMSetRenderTargets(1, g.hdRtv.GetAddressOf(), nullptr);
  g.ctx->PSSetShaderResources(0, 1, &src);
  g.ctx->PSSetShader(g.psH.Get(), nullptr, 0);
  g.ctx->Draw(3, 0);

  g.ctx->OMSetRenderTargets(1, &dst, nullptr);
  ID3D11ShaderResourceView* both[2] = {src, g.hdSrv.Get()};
  g.ctx->PSSetShaderResources(0, 2, both);
  g.ctx->PSSetShader(g.psV.Get(), nullptr, 0);
  g.ctx->Draw(3, 0);
  g.ctx->PSSetShaderResources(0, 2, none);
  return true;
}

// ---- Screen capture: the monitor's desktop picture, without the lens's own windows ----
struct Capture {
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIOutput1> output;
  ComPtr<IDXGIOutputDuplication> dup;
  HMONITOR monitor = nullptr;
  RECT desktop{};  // the monitor's rectangle in screen pixels
};

bool findOutput(HMONITOR monitor, Capture& c) {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  ComPtr<IDXGIAdapter> adapter;
  for (UINT a = 0; factory->EnumAdapters(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
      DXGI_OUTPUT_DESC d{};
      output->GetDesc(&d);
      if (d.Monitor == monitor && SUCCEEDED(output.As(&c.output))) {
        c.adapter = adapter;
        c.monitor = monitor;
        c.desktop = d.DesktopCoordinates;
        return true;
      }
    }
  }
  return false;
}

// ---- The lens ----
struct Recorder {
  bool active = false;
  std::wstring outPath;
  ULONGLONG stopAt = 0;
  ULONGLONG nextEmit = 0;
  HMONITOR monitor = nullptr;
  RECT desktop{};
  int w = 0, h = 0;
  Gpu gpu;      // idle-time capture device (released while L.on captures same monitor)
  Capture cap;
  ComPtr<ID3D11Texture2D> deskStage;  // staging on whichever device owns capture
  ID3D11Device* deskStageDev = nullptr;
  ComPtr<ID3D11Texture2D> ovStage;    // staging for L.backTex on L.gpu.dev
  int ovW = 0, ovH = 0;
  std::vector<uint8_t> deskPixels;    // W * H * 4 BGRA top-down
  std::vector<uint8_t> ovPixels;      // ovW * ovH * 4 BGRA top-down
  bool haveDesk = false;
  bool haveOv = false;
  HDC dibDc = nullptr;
  HBITMAP dibBmp = nullptr;
  HGDIOBJ dibOld = nullptr;
  uint8_t* dibBits = nullptr;
  HANDLE pipeWrite = nullptr;
  HANDLE proc = nullptr;
} R;

struct Lens {
  HINSTANCE inst = nullptr;
  HWND owner = nullptr;    // hidden window: hot keys, notification icon, timer
  HWND overlay = nullptr;  // the view, over the program's viewer
  HWND hud = nullptr;      // sigma and gain, shown briefly after a change
  HWND pill = nullptr;     // Floating toggle button (draggable, no focus steal, excluded from capture)
  HWND picker = nullptr;   // 1-click crosshair viewer picker
  HWND pickerHud = nullptr;
  bool pillVisible = true;
  bool pillHover = false;
  bool pillDragging = false;
  bool pillDown = false;
  POINT pillDownPt{};
  POINT pillStartPos{};
  int pillX = INT_MIN, pillY = INT_MIN;
  bool on = false;
  bool haveFrame = false;  // at least one desktop image copied into copy
  HWND top = nullptr, child = nullptr;  // the program's window and, when it has one, its viewer window
  HWND lastTop = nullptr, lastChild = nullptr;
  ComPtr<IUIAutomationElement> element;      // the viewer as UI Automation sees it, when it has no window of its own
  ComPtr<IUIAutomationElement> lastElement;  // remembered for one-click button toggle
  bool dustbuster = false;
  RECT region{};
  double sigma = kSigmaDefault, gain = kGainDefault, zoom = 1;
  bool zoomKnown = false;
  Gpu gpu;
  Capture cap;
  ComPtr<IDXGISwapChain> swap;
  ComPtr<ID3D11Texture2D> backTex;
  ComPtr<ID3D11RenderTargetView> back;
  ComPtr<ID3D11Texture2D> copy;
  ComPtr<ID3D11ShaderResourceView> copySrv;
  int copyW = 0, copyH = 0;
  bool dirty = false;
  ULONGLONG hudUntil = 0, nextTrack = 0, nextCapture = 0;
  std::wstring hudText, settingsPath;
} L;

const UINT kTrayMessage = WM_APP + 1;
// Ctrl+Alt+Shift avoids all default shortcuts in Resolve, Phoenix, DustBuster+/DIAMANT,
// Nuke, Natron and Windows (Ctrl+Alt+H collides with Nuke/Resolve; Ctrl+Alt+-/+/0 with DustBuster+).
const UINT kHotkeyMods = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
enum HotKey { KeyToggle = 1, KeySigmaDown, KeySigmaUp, KeyGainDown, KeyGainUp, KeyDefaults };

void loadSettings() {
  PWSTR roaming = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming))) return;
  const std::filesystem::path dir = std::filesystem::path(roaming) / L"Fabiocolor" / L"High frequency view";
  CoTaskMemFree(roaming);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  L.settingsPath = (dir / L"settings.ini").wstring();
  wchar_t buf[64];
  auto get = [&](const wchar_t* key, double def) {
    GetPrivateProfileStringW(L"lens", key, L"", buf, 64, L.settingsPath.c_str());
    return buf[0] ? _wtof(buf) : def;
  };
  L.sigma = std::clamp(get(L"sigma", kSigmaDefault), 0.5, 50.0);
  L.gain = std::clamp(get(L"gain", kGainDefault), 0.0, 20.0);
  L.pillVisible = GetPrivateProfileIntW(L"lens", L"pillVisible", 1, L.settingsPath.c_str()) != 0;
  GetPrivateProfileStringW(L"lens", L"pillX", L"", buf, 64, L.settingsPath.c_str());
  if (buf[0]) L.pillX = _wtoi(buf);
  GetPrivateProfileStringW(L"lens", L"pillY", L"", buf, 64, L.settingsPath.c_str());
  if (buf[0]) L.pillY = _wtoi(buf);
}
void saveSettings() {
  if (L.settingsPath.empty()) return;
  wchar_t buf[64];
  swprintf_s(buf, L"%.4g", L.sigma);
  WritePrivateProfileStringW(L"lens", L"sigma", buf, L.settingsPath.c_str());
  swprintf_s(buf, L"%.4g", L.gain);
  WritePrivateProfileStringW(L"lens", L"gain", buf, L.settingsPath.c_str());
  WritePrivateProfileStringW(L"lens", L"pillVisible", L.pillVisible ? L"1" : L"0", L.settingsPath.c_str());
  if (L.pillX != INT_MIN && L.pillY != INT_MIN) {
    swprintf_s(buf, L"%d", L.pillX);
    WritePrivateProfileStringW(L"lens", L"pillX", buf, L.settingsPath.c_str());
    swprintf_s(buf, L"%d", L.pillY);
    WritePrivateProfileStringW(L"lens", L"pillY", buf, L.settingsPath.c_str());
  }
}

std::wstring exeName(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  std::wstring name;
  if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    wchar_t path[MAX_PATH * 2];
    DWORD n = DWORD(std::size(path));
    if (QueryFullProcessImageNameW(p, 0, path, &n)) name = std::filesystem::path(path).filename().wstring();
    CloseHandle(p);
  }
  return name;
}

bool sameRect(const RECT& a, const RECT& b) { return !memcmp(&a, &b, sizeof(RECT)); }

// UI Automation asks the program's own interface thread and waits for the answer. The lens's
// windows belong to that program's window, so a wait on the lens's thread while the program is
// busy (a repair being computed) stalls both. Every UI Automation call therefore runs on this
// thread; the lens's thread only reads the last answers.
struct Watcher {
  std::mutex m;
  std::condition_variable cv;
  std::thread thread;
  std::deque<std::function<void(IUIAutomation*)>> tasks;
  bool quit = false;
  unsigned generation = 0;  // one per watched viewer: late answers about an earlier one are dropped
  HWND top = nullptr;
  bool wantZoom = false;
  ComPtr<IUIAutomationElement> element;
  bool rectOk = false;
  RECT rect{};
  double zoom = 0;  // 0: not known
} W;

ComPtr<IUIAutomationElement> findZoomButton(IUIAutomation* uia, HWND top);

void watcherThread() {
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  {
    ComPtr<IUIAutomation> uia;
    CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));
    ComPtr<IUIAutomationElement> zoomButton;
    unsigned zoomGeneration = 0;
    ULONGLONG nextFind = 0;
    std::unique_lock<std::mutex> lock(W.m);
    while (!W.quit) {
      if (!W.tasks.empty()) {
        auto task = std::move(W.tasks.front());
        W.tasks.pop_front();
        lock.unlock();
        task(uia.Get());
        task = nullptr;
        lock.lock();
        continue;
      }
      if (!W.top || !uia) {
        zoomButton.Reset();
        W.cv.wait(lock);
        continue;
      }
      const unsigned gen = W.generation;
      const HWND top = W.top;
      const bool wantZoom = W.wantZoom;
      const ComPtr<IUIAutomationElement> element = W.element;
      lock.unlock();
      if (zoomGeneration != gen) zoomGeneration = gen, zoomButton.Reset(), nextFind = 0;
      RECT r{};
      bool rectOk = false;
      double zoom = 0;
      const bool hung = IsHungAppWindow(top) != FALSE;  // leave a busy program alone
      if (!hung) {
        if (element) rectOk = SUCCEEDED(element->get_CurrentBoundingRectangle(&r));
        if (wantZoom && !zoomButton && GetTickCount64() >= nextFind) {
          zoomButton = findZoomButton(uia.Get(), top);
          nextFind = GetTickCount64() + 3000;
        }
        if (zoomButton) {
          BSTR name = nullptr;
          if (SUCCEEDED(zoomButton->get_CurrentName(&name)) && name) zoom = _wtof(name) / 100;
          else zoomButton.Reset();
          SysFreeString(name);
        }
      }
      lock.lock();
      if (gen == W.generation && !hung) {
        if (element) W.rectOk = rectOk, W.rect = r;
        if (zoom > 0.01 && zoom < 64) W.zoom = zoom;
      }
      W.cv.wait_for(lock, std::chrono::milliseconds(element ? 100 : 200));
    }
    W.element.Reset();
    W.tasks.clear();
  }
  if (com) CoUninitialize();
}

// Runs f on the watcher's thread and waits for it, at most ms. f must own what it uses: it may
// still be running after a timeout. Messages other programs send to the lens's windows are
// answered meanwhile (UI Automation may ask the floating button about itself).
bool onWatcher(DWORD ms, std::function<void(IUIAutomation*)> f) {
  const std::shared_ptr<void> done(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
  if (!done) return false;
  {
    std::lock_guard<std::mutex> lock(W.m);
    W.tasks.push_back([f = std::move(f), done](IUIAutomation* uia) {
      if (uia) f(uia);
      SetEvent(done.get());
    });
  }
  W.cv.notify_one();
  const ULONGLONG until = GetTickCount64() + ms;
  for (;;) {
    const ULONGLONG now = GetTickCount64();
    if (now >= until) return false;
    HANDLE h = done.get();
    const DWORD r = MsgWaitForMultipleObjects(1, &h, FALSE, DWORD(until - now), QS_SENDMESSAGE);
    if (r == WAIT_OBJECT_0) return true;
    if (r != WAIT_OBJECT_0 + 1) return false;
    MSG m;
    PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
  }
}

// Ends the watcher. If a program is not answering it, the process exits without waiting for it.
void stopWatcher() {
  {
    std::lock_guard<std::mutex> lock(W.m);
    W.quit = true;
  }
  W.cv.notify_one();
  if (WaitForSingleObject(W.thread.native_handle(), 2000) == WAIT_OBJECT_0) {
    W.thread.join();
  } else {
    TerminateProcess(GetCurrentProcess(), 0);
  }
}

void watch(HWND top, bool wantZoom, const ComPtr<IUIAutomationElement>& element, const RECT& rect) {
  {
    std::lock_guard<std::mutex> lock(W.m);
    ++W.generation;
    W.top = top, W.wantZoom = wantZoom, W.element = element;
    W.rectOk = true, W.rect = rect, W.zoom = 0;
  }
  W.cv.notify_one();
}

// The viewer's rectangle on screen now; false when it is gone or hidden.
bool currentRegion(RECT& r) {
  if (!IsWindow(L.top) || IsIconic(L.top) || !IsWindowVisible(L.top)) return false;
  if (L.child) {
    if (!IsWindow(L.child) || !IsWindowVisible(L.child) || !GetWindowRect(L.child, &r)) return false;
  } else if (L.element) {
    std::lock_guard<std::mutex> lock(W.m);
    if (!W.rectOk) return false;
    r = W.rect;
  } else {
    POINT p{0, 0};
    if (!GetClientRect(L.top, &r) || !ClientToScreen(L.top, &p)) return false;
    OffsetRect(&r, p.x, p.y);
  }
  MONITORINFO mi{sizeof(mi)};
  if (!GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) return false;
  RECT clipped;
  if (!IntersectRect(&clipped, &r, &mi.rcMonitor)) return false;  // one monitor at a time
  r = clipped;
  return r.right - r.left >= 64 && r.bottom - r.top >= 64;
}

void showHud() {
  wchar_t buf[160];
  if (L.zoomKnown)
    swprintf_s(buf, L"High frequency   sigma %.3g px   gain %.3g   (zoom %.0f%%)", L.sigma, L.gain, L.zoom * 100);
  else
    swprintf_s(buf, L"High frequency   sigma %.3g screen px   gain %.3g", L.sigma, L.gain);
  L.hudText = buf;
  L.hudUntil = GetTickCount64() + 1800;
  if (L.hud) {
    RECT hr{};
    GetWindowRect(L.hud, &hr);
    const int hw = hr.right - hr.left;
    const int hx = int(L.region.left) + std::max<int>(12, (int(L.region.right - L.region.left) - hw) / 2);
    SetWindowPos(L.hud, HWND_TOP, hx, L.region.top + 12, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(L.hud, SW_SHOWNOACTIVATE);
    InvalidateRect(L.hud, nullptr, TRUE);
  }
}

void releaseSurface() {
  L.back.Reset(), L.backTex.Reset(), L.copySrv.Reset(), L.copy.Reset();
  R.ovStage.Reset();
  R.ovW = R.ovH = 0;
  R.haveOv = false;
  L.copyW = L.copyH = 0;
  L.haveFrame = false;
}

void updatePillVisual();
void recStartIdleCapture();
void recStopIdleCapture();

void lensOff() {
  if (!L.on) return;
  L.on = false;
  for (int id : {KeySigmaDown, KeySigmaUp, KeyGainDown, KeyGainUp, KeyDefaults}) UnregisterHotKey(L.owner, id);
  releaseSurface();
  L.swap.Reset();
  L.cap = Capture();
  L.gpu = Gpu();
  R.deskStage.Reset();
  R.deskStageDev = nullptr;
  if (L.hud) DestroyWindow(L.hud), L.hud = nullptr;
  if (L.overlay) DestroyWindow(L.overlay), L.overlay = nullptr;
  L.element.Reset();
  watch(nullptr, false, nullptr, RECT{});
  L.top = L.child = nullptr;
  updatePillVisual();
  if (R.active) recStartIdleCapture();
}

// A window that shows above the program's window (it belongs to it), takes no input and no
// focus, and is left out of screen captures, so the capture below sees the program's own picture.
HWND makeWindow(const wchar_t* cls, const RECT& r, HWND parent) {
  HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"", WS_POPUP, r.left,
                           r.top, r.right - r.left, r.bottom - r.top, parent, nullptr, L.inst, nullptr);
  if (!h) return nullptr;
  SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
  if (!SetWindowDisplayAffinity(h, 0x11 /* WDA_EXCLUDEFROMCAPTURE */)) {
    DestroyWindow(h);  // without it the lens would filter its own output
    return nullptr;
  }
  return h;
}

bool startCapture() {
  L.cap = Capture();
  if (!findOutput(MonitorFromRect(&L.region, MONITOR_DEFAULTTONEAREST), L.cap)) return false;
  if (!gpuInit(L.gpu, L.cap.adapter.Get())) return false;
  return SUCCEEDED(L.cap.output->DuplicateOutput(L.gpu.dev.Get(), &L.cap.dup));
}

bool makeSwapChain() {
  ComPtr<IDXGIFactory> factory;
  if (FAILED(L.cap.adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferDesc.Width = UINT(L.region.right - L.region.left);
  sd.BufferDesc.Height = UINT(L.region.bottom - L.region.top);
  sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;  // no gamma step: the view's values go to the screen as they are
  sd.SampleDesc.Count = 1;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = 1;
  sd.OutputWindow = L.overlay;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  if (FAILED(factory->CreateSwapChain(L.gpu.dev.Get(), &sd, &L.swap))) return false;
  factory->MakeWindowAssociation(L.overlay, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
  return true;
}

bool makeSurface() {
  releaseSurface();
  const int w = L.region.right - L.region.left, h = L.region.bottom - L.region.top;
  if (FAILED(L.swap->ResizeBuffers(1, UINT(w), UINT(h), DXGI_FORMAT_B8G8R8A8_UNORM, 0))) return false;
  ComPtr<ID3D11Texture2D> buffer;
  if (FAILED(L.swap->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return false;
  L.backTex = buffer;
  if (FAILED(L.gpu.dev->CreateRenderTargetView(buffer.Get(), nullptr, &L.back))) return false;
  if (!makeTexture(L.gpu, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, nullptr, 0, L.copy)) return false;
  if (FAILED(L.gpu.dev->CreateShaderResourceView(L.copy.Get(), nullptr, &L.copySrv))) return false;
  L.copyW = w, L.copyH = h;
  return true;
}

// DustBuster+ shows the viewer's zoom as the name of a button ("123%"). Names and places of all
// buttons come back in one request, not one per button. Watcher's thread only.
ComPtr<IUIAutomationElement> findZoomButtonIn(IUIAutomation* uia, HWND rootHwnd) {
  ComPtr<IUIAutomationElement> root, bestElem;
  ComPtr<IUIAutomationCondition> buttons;
  ComPtr<IUIAutomationCacheRequest> cache;
  ComPtr<IUIAutomationElementArray> all;
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_I4;
  v.lVal = UIA_ButtonControlTypeId;
  if (SUCCEEDED(uia->ElementFromHandle(rootHwnd, &root)) && root &&
      SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &buttons)) &&
      SUCCEEDED(uia->CreateCacheRequest(&cache)) && SUCCEEDED(cache->AddProperty(UIA_NamePropertyId)) &&
      SUCCEEDED(cache->AddProperty(UIA_BoundingRectanglePropertyId)) &&
      SUCCEEDED(root->FindAllBuildCache(TreeScope_Descendants, buttons.Get(), cache.Get(), &all)) && all) {
    int n = 0;
    all->get_Length(&n);
    LONG best = LONG_MAX;
    for (int i = 0; i < n; ++i) {
      ComPtr<IUIAutomationElement> e;
      BSTR name = nullptr;
      RECT r{};
      if (FAILED(all->GetElement(i, &e)) || FAILED(e->get_CachedName(&name)) || !name) continue;
      const size_t len = wcslen(name);
      bool percent = len >= 2 && name[len - 1] == L'%';
      for (size_t k = 0; percent && k + 1 < len; ++k) percent = iswdigit(name[k]) != 0;
      SysFreeString(name);
      // The viewer's zoom button sits in the viewing toolbar, above the timeline's own.
      if (percent && SUCCEEDED(e->get_CachedBoundingRectangle(&r)) && r.top < best) best = r.top, bestElem = e;
    }
  }
  return bestElem;
}

ComPtr<IUIAutomationElement> findZoomButton(IUIAutomation* uia, HWND top) {
  if (auto found = findZoomButtonIn(uia, top)) return found;
  // With Detach Display, the viewer is a second top-level window while the zoom button stays on
  // DustBuster+'s main window (same process).
  struct Search {
    IUIAutomation* uia;
    DWORD pid;
    HWND skip;
    ComPtr<IUIAutomationElement> found;
  } s{uia, 0, top, nullptr};
  GetWindowThreadProcessId(top, &s.pid);
  EnumWindows(
      [](HWND h, LPARAM lp) -> BOOL {
        auto* ctx = reinterpret_cast<Search*>(lp);
        if (h == ctx->skip || !IsWindowVisible(h)) return TRUE;
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != ctx->pid) return TRUE;
        ctx->found = findZoomButtonIn(ctx->uia, h);
        return ctx->found ? FALSE : TRUE;
      },
      reinterpret_cast<LPARAM>(&s));
  return s.found;
}

// Takes the zoom the watcher last read.
void readZoom() {
  double z = 0;
  {
    std::lock_guard<std::mutex> lock(W.m);
    z = W.zoom;
  }
  if (z > 0 && (!L.zoomKnown || z != L.zoom)) {
    L.zoom = z, L.zoomKnown = true, L.dirty = true;
    showHud();
  }
}

bool isShellWindow(HWND hwnd) {
  wchar_t cls[64]{};
  GetClassNameW(hwnd, cls, 64);
  return !_wcsicmp(cls, L"Progman") || !_wcsicmp(cls, L"WorkerW") || !_wcsicmp(cls, L"Shell_TrayWnd") ||
         !_wcsicmp(cls, L"Shell_SecondaryTrayWnd");
}

// Forward declarations for recorder hooks called from lensStart/frame.
void recCopyDesktop(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* desktop);
void recCopyOverlay();
void recEmitIfDue();
void recTickIdle();

bool lensStart(HWND target, HWND child, ComPtr<IUIAutomationElement> elem, const RECT& elemRect = RECT{}) {
  if (!target || !IsWindow(target) || IsIconic(target) || !IsWindowVisible(target)) return false;
  if (R.active) recStopIdleCapture();
  L.top = target;
  L.child = child;
  L.element = elem;
  L.dustbuster = !_wcsicmp(exeName(L.top).c_str(), L"DustBuster+.exe");
  L.zoom = 1, L.zoomKnown = false;
  watch(L.top, L.dustbuster, L.element, elemRect);

  if (!currentRegion(L.region) || !startCapture()) {
    L.top = L.child = nullptr;
    L.element.Reset();
    watch(nullptr, false, nullptr, RECT{});
    L.cap = Capture();
    L.gpu = Gpu();
    if (R.active) recStartIdleCapture();
    MessageBeep(MB_ICONWARNING);
    return false;
  }
  L.overlay = makeWindow(L"FabiocolorHighFrequencyLens", L.region, L.top);
  if (L.overlay) {
    const int hw = MulDiv(430, int(GetDpiForWindow(L.overlay)), 96);
    const int hh = MulDiv(30, int(GetDpiForWindow(L.overlay)), 96);
    const int hx = int(L.region.left) + std::max<int>(12, (int(L.region.right - L.region.left) - hw) / 2);
    RECT hr{hx, L.region.top + 12, hx + hw, L.region.top + 12 + hh};
    L.hud = makeWindow(L"FabiocolorHighFrequencyLensHud", hr, L.overlay);
  }
  if (!L.overlay || !makeSwapChain() || !makeSurface()) {
    L.on = true;  // so lensOff releases what was made
    lensOff();
    MessageBeep(MB_ICONWARNING);
    return false;
  }
  L.on = true;
  L.haveFrame = false;
  L.dirty = false;
  L.nextTrack = L.nextCapture = 0;
  L.lastTop = L.top;
  L.lastChild = L.child;
  L.lastElement = L.element;
  RegisterHotKey(L.owner, KeySigmaDown, kHotkeyMods, VK_OEM_4);
  RegisterHotKey(L.owner, KeySigmaUp, kHotkeyMods, VK_OEM_6);
  RegisterHotKey(L.owner, KeyGainDown, kHotkeyMods, VK_OEM_MINUS);
  RegisterHotKey(L.owner, KeyGainUp, kHotkeyMods, VK_OEM_PLUS);
  RegisterHotKey(L.owner, KeyDefaults, kHotkeyMods, '0');
  readZoom();
  updatePillVisual();
  if (L.pill && IsWindowVisible(L.pill))
    SetWindowPos(L.pill, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  return true;
}

// What the watcher found for the lens to start on.
struct Pick {
  ComPtr<IUIAutomationElement> element;
  RECT rect{};
};

void lensOnAtPoint(POINT pt) {
  // Prefer the window under the pointer (so a detached 2nd-monitor viewer or unfocused player
  // works without clicking it first); fall back to the foreground window over the desktop/taskbar.
  HWND under = WindowFromPoint(pt);
  HWND target = under ? GetAncestor(under, GA_ROOT) : nullptr;
  DWORD pid = 0;
  if (target) GetWindowThreadProcessId(target, &pid);
  if (!target || pid == GetCurrentProcessId() || isShellWindow(target)) {
    target = GetAncestor(GetForegroundWindow(), GA_ROOT);
    if (!target) return;
    GetWindowThreadProcessId(target, &pid);
    if (pid == GetCurrentProcessId() || isShellWindow(target)) return;
    under = nullptr;
  }
  HWND child = nullptr;
  auto pick = std::make_shared<Pick>();
  if (under && under != target && GetAncestor(under, GA_ROOT) == target) {
    child = under;
  } else {
    RECT wr{};
    GetWindowRect(target, &wr);
    if (!onWatcher(1500, [=](IUIAutomation* uia) {
          ComPtr<IUIAutomationElement> e;
          RECT er{};
          int epid = 0;
          if (SUCCEEDED(uia->ElementFromPoint(pt, &e)) && e && SUCCEEDED(e->get_CurrentProcessId(&epid)) && DWORD(epid) == pid &&
              SUCCEEDED(e->get_CurrentBoundingRectangle(&er)) && er.right - er.left >= 200 && er.bottom - er.top >= 200 &&
              (er.right - er.left < wr.right - wr.left || er.bottom - er.top < wr.bottom - wr.top))
            pick->element = e, pick->rect = er;
        }))
      pick = std::make_shared<Pick>();  // no answer in time: the whole window
  }
  lensStart(target, child, pick->element, pick->rect);
}

void lensOn() {
  POINT pt{};
  GetCursorPos(&pt);
  lensOnAtPoint(pt);
}

// Auto-finds the main viewer pane inside a host window when toggled from the floating button.
void lensOnFromButton() {
  HWND fg = GetAncestor(GetForegroundWindow(), GA_ROOT);
  DWORD pid = 0;
  if (fg) GetWindowThreadProcessId(fg, &pid);
  HWND target = (fg && pid != GetCurrentProcessId() && !isShellWindow(fg) && IsWindowVisible(fg) && !IsIconic(fg)) ? fg : nullptr;
  if (!target && L.lastTop && IsWindow(L.lastTop) && IsWindowVisible(L.lastTop) && !IsIconic(L.lastTop)) target = L.lastTop;
  if (!target) {
    // Pick the topmost visible non-shell app window in Z-order.
    struct FindTop {
      DWORD selfPid;
      HWND found;
    } ft{GetCurrentProcessId(), nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
          auto* f = reinterpret_cast<FindTop*>(lp);
          if (!IsWindowVisible(h) || IsIconic(h) || isShellWindow(h)) return TRUE;
          DWORD p = 0;
          GetWindowThreadProcessId(h, &p);
          if (p == f->selfPid) return TRUE;
          const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
          if (ex & WS_EX_TOOLWINDOW) return TRUE;
          RECT r{};
          if (GetWindowRect(h, &r) && r.right - r.left >= 300 && r.bottom - r.top >= 200) {
            f->found = h;
            return FALSE;
          }
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&ft));
    target = ft.found;
  }
  if (!target) {
    MessageBeep(MB_ICONWARNING);
    return;
  }
  GetWindowThreadProcessId(target, &pid);

  // 1. Reuse the previously targeted viewer pane if it still belongs to this host and is visible.
  if (target == L.lastTop) {
    if (L.lastChild && IsWindow(L.lastChild) && IsWindowVisible(L.lastChild) && GetAncestor(L.lastChild, GA_ROOT) == target) {
      lensStart(target, L.lastChild, nullptr);
      return;
    }
    if (L.lastElement) {
      auto last = std::make_shared<Pick>();
      last->element = L.lastElement;
      if (onWatcher(1500, [last](IUIAutomation*) {
            if (FAILED(last->element->get_CurrentBoundingRectangle(&last->rect))) last->rect = RECT{};
          }) &&
          last->rect.right - last->rect.left >= 200 && last->rect.bottom - last->rect.top >= 200) {
        lensStart(target, nullptr, last->element, last->rect);
        return;
      }
    }
  }

  // 2. Check for a dedicated viewer leaf child HWND (DustBuster+, Phoenix, Natron, Nuke).
  // Skip container/splitter HWNDs that have child windows of their own, and prefer a large
  // leaf viewport in the upper half of the host (Viewers sit above Node Graphs / Timelines).
  RECT cr{}, wrTop{};
  GetClientRect(target, &cr);
  GetWindowRect(target, &wrTop);
  const long long clientArea = std::max<long long>(1, static_cast<long long>(cr.right - cr.left) * (cr.bottom - cr.top));
  struct ChildPick {
    long long minArea, maxArea, bestScore;
    int midY;
    HWND best;
  } cp{clientArea / 12, (clientArea * 92) / 100, 0, int(wrTop.top + (wrTop.bottom - wrTop.top) / 2), nullptr};
  EnumChildWindows(
      target,
      [](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<ChildPick*>(lp);
        if (!IsWindowVisible(h) || GetWindow(h, GW_CHILD) != nullptr) return TRUE;
        RECT r{};
        if (!GetWindowRect(h, &r)) return TRUE;
        const long long w = r.right - r.left, hgt = r.bottom - r.top;
        const long long area = w * hgt;
        if (w >= 300 && hgt >= 180 && area >= c->minArea && area <= c->maxArea) {
          const int cy = int((r.top + r.bottom) / 2);
          // Favor viewports in the upper half over bottom node graphs / timelines.
          const long long score = area * (cy < c->midY ? 4 : 1);
          if (score > c->bestScore) {
            c->bestScore = score;
            c->best = h;
          }
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&cp));
  if (cp.best) {
    lensStart(target, cp.best, nullptr);
    return;
  }

  // 3. UI Automation probe in the upper-center viewer region (Resolve, Natron, Nuke, Qt apps).
  RECT wr{};
  GetWindowRect(target, &wr);
  auto pick = std::make_shared<Pick>();
  const bool answered = onWatcher(1500, [=](IUIAutomation* uia) {
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    const double probes[][2] = {{0.35, 0.30}, {0.50, 0.30}, {0.50, 0.42}, {0.28, 0.38}};
    long long bestArea = 0;
    for (const auto& pr : probes) {
      POINT pt{wr.left + int(ww * pr[0]), wr.top + int(wh * pr[1])};
      ComPtr<IUIAutomationElement> e;
      RECT er{};
      int epid = 0;
      if (SUCCEEDED(uia->ElementFromPoint(pt, &e)) && e && SUCCEEDED(e->get_CurrentProcessId(&epid)) && DWORD(epid) == pid &&
          SUCCEEDED(e->get_CurrentBoundingRectangle(&er))) {
        const long long ew = er.right - er.left, eh = er.bottom - er.top;
        const long long area = ew * eh;
        if (ew >= 300 && eh >= 200 && (ew < ww - 20 || eh < wh - 40) && area > bestArea) {
          bestArea = area;
          pick->element = e, pick->rect = er;
        }
      }
    }
  });
  if (answered && pick->element) {
    lensStart(target, nullptr, pick->element, pick->rect);
    return;
  }

  // 4. Fall back to the host's full client area (standalone players, detached viewer windows).
  lensStart(target, nullptr, nullptr);
}

// Follows the viewer: moved, resized, hidden, closed.
void track() {
  RECT r;
  if (!currentRegion(r)) {
    lensOff();
    return;
  }
  if (!sameRect(r, L.region)) {
    const bool resized = r.right - r.left != L.region.right - L.region.left || r.bottom - r.top != L.region.bottom - L.region.top;
    const bool moved = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST) != L.cap.monitor;
    L.region = r;
    if (moved) {  // another monitor, possibly another adapter: switch off; Ctrl+Alt+Shift+H starts it there
      lensOff();
      return;
    }
    SetWindowPos(L.overlay, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    if (resized && !makeSurface()) {
      lensOff();
      return;
    }
    L.dirty = false;  // wait for the next captured frame: the copy is empty after a resize
    L.nextCapture = 0;
  }
  readZoom();
}

// One step: take the desktop picture if it changed, draw the view of the viewer's part of it.
void frame() {
  const ULONGLONG now = GetTickCount64();
  if (now >= L.nextTrack) {
    L.nextTrack = now + 100;
    track();
    if (!L.on) return;
  }
  if (L.hud && L.hudUntil && now > L.hudUntil) ShowWindow(L.hud, SW_HIDE), L.hudUntil = 0;
  if (!L.cap.dup) {  // lost (display mode change, secure desktop): try again shortly
    if (now < L.nextCapture) {
      Sleep(10);
      return;
    }
    L.nextCapture = now + 500;
    if (FAILED(L.cap.output->DuplicateOutput(L.gpu.dev.Get(), &L.cap.dup))) return;
  }
  DXGI_OUTDUPL_FRAME_INFO info{};
  ComPtr<IDXGIResource> resource;
  const HRESULT hr = L.cap.dup->AcquireNextFrame(8, &info, &resource);
  if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
    // nothing new on screen
  } else if (FAILED(hr)) {
    L.cap.dup.Reset();
    return;
  } else {
    ComPtr<ID3D11Texture2D> desktop;
    if (info.LastPresentTime.QuadPart != 0 && SUCCEEDED(resource.As(&desktop))) {
      D3D11_TEXTURE2D_DESC dd{};
      desktop->GetDesc(&dd);
      D3D11_BOX box{};
      box.left = UINT(std::clamp<LONG>(L.region.left - L.cap.desktop.left, 0, LONG(dd.Width)));
      box.top = UINT(std::clamp<LONG>(L.region.top - L.cap.desktop.top, 0, LONG(dd.Height)));
      box.right = std::min(box.left + UINT(L.copyW), dd.Width);
      box.bottom = std::min(box.top + UINT(L.copyH), dd.Height);
      box.back = 1;
      if (box.right > box.left && box.bottom > box.top && dd.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        L.gpu.ctx->CopySubresourceRegion(L.copy.Get(), 0, 0, 0, 0, desktop.Get(), 0, &box);
        if (R.active && L.cap.monitor == R.monitor) recCopyDesktop(L.gpu.dev.Get(), L.gpu.ctx.Get(), desktop.Get());
        L.haveFrame = true;
        L.dirty = true;
      }
    }
    L.cap.dup->ReleaseFrame();
  }
  if (L.dirty && L.haveFrame) {
    L.dirty = false;
    const double sigma = std::min(kMaxScreenSigma, L.sigma * (L.zoomKnown ? L.zoom : 1.0));
    if (!gpuFilter(L.gpu, L.copySrv.Get(), 0, 0, L.copyW, L.copyH, sigma, L.gain, L.back.Get())) return;
    if (R.active && L.cap.monitor == R.monitor) recCopyOverlay();
    L.swap->Present(0, 0);
    if (!IsWindowVisible(L.overlay)) {
      ShowWindow(L.overlay, SW_SHOWNOACTIVATE);
      showHud();
    }
  }
  if (R.active) recEmitIfDue();
}

void adjust(int key) {
  switch (key) {
    case KeySigmaDown: L.sigma = std::max(0.5, L.sigma / 1.25); break;
    case KeySigmaUp: L.sigma = std::min(50.0, L.sigma * 1.25); break;
    case KeyGainDown: L.gain = std::max(0.0, L.gain - 1); break;
    case KeyGainUp: L.gain = std::min(20.0, L.gain + 1); break;
    case KeyDefaults: L.sigma = kSigmaDefault, L.gain = kGainDefault; break;
  }
  saveSettings();
  L.dirty = true;
  showHud();
}

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"FabiocolorHighFrequencyLens";

bool hasRunValue(HKEY root) {
  HKEY k = nullptr;
  if (RegOpenKeyExW(root, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
  const bool ok = RegQueryValueExW(k, kRunValue, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
  RegCloseKey(k);
  return ok;
}

void setUserAutostart(bool enable) {
  HKEY k = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
  if (enable) {
    wchar_t exe[MAX_PATH * 2]{};
    if (GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)))) {
      const std::wstring cmd = std::wstring(L"\"") + exe + L"\" --lens";
      RegSetValueExW(k, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    }
  } else {
    RegDeleteValueW(k, kRunValue);
  }
  RegCloseKey(k);
}

void trayIcon(bool add) {
  NOTIFYICONDATAW n{sizeof(n)};
  n.hWnd = L.owner;
  n.uID = 1;
  n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  n.uCallbackMessage = kTrayMessage;
  n.hIcon = LoadIconW(L.inst, MAKEINTRESOURCEW(1));
  wcscpy_s(n.szTip, L"High frequency view (Ctrl+Alt+Shift+H over any viewer)");
  Shell_NotifyIconW(add ? NIM_ADD : NIM_DELETE, &n);
}

void trayHotkeyTaken() {
  NOTIFYICONDATAW n{sizeof(n)};
  n.hWnd = L.owner;
  n.uID = 1;
  n.uFlags = NIF_INFO;
  n.dwInfoFlags = NIIF_WARNING;
  wcscpy_s(n.szInfoTitle, L"High frequency view");
  wcscpy_s(n.szInfo, L"Ctrl+Alt+Shift+H is taken by another program. Use the floating HF button or this icon's menu instead.");
  Shell_NotifyIconW(NIM_MODIFY, &n);
}

void paintPill(HDC dc, int w, int h, int dpi) {
  const int r = h;
  const COLORREF bgCol = L.on ? (L.pillHover ? RGB(26, 48, 52) : RGB(19, 36, 40))
                              : (L.pillHover ? RGB(42, 46, 54) : RGB(26, 28, 33));
  const COLORREF borderCol = L.on ? RGB(56, 214, 174) : (L.pillHover ? RGB(130, 140, 155) : RGB(78, 84, 94));
  const COLORREF dotCol = L.on ? RGB(56, 214, 174) : RGB(120, 128, 140);
  const COLORREF textCol = L.on ? RGB(242, 252, 249) : RGB(218, 224, 232);

  HBRUSH bg = CreateSolidBrush(bgCol);
  HPEN pen = CreatePen(PS_SOLID, std::max(1, MulDiv(1, dpi, 96)), borderCol);
  HGDIOBJ oldB = SelectObject(dc, bg);
  HGDIOBJ oldP = SelectObject(dc, pen);
  RoundRect(dc, 0, 0, w, h, r, r);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(bg);
  DeleteObject(pen);

  // Status dot on the left
  const int dotD = std::max(7, MulDiv(8, dpi, 96));
  const int dotX = MulDiv(11, dpi, 96);
  const int dotY = (h - dotD) / 2;
  HBRUSH db = CreateSolidBrush(dotCol);
  HPEN dp = CreatePen(PS_NULL, 0, 0);
  oldB = SelectObject(dc, db);
  oldP = SelectObject(dc, dp);
  Ellipse(dc, dotX, dotY, dotX + dotD, dotY + dotD);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(db);
  DeleteObject(dp);

  // Label "HF"
  HFONT font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, L"Segoe UI");
  HGDIOBJ oldF = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, textCol);
  RECT tr{dotX + dotD + MulDiv(5, dpi, 96), 0, w - MulDiv(8, dpi, 96), h};
  DrawTextW(dc, L"HF", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  SelectObject(dc, oldF);
  DeleteObject(font);
}

void updatePillVisual() {
  if (!L.pill) return;
  const BYTE alpha = (L.on || L.pillHover || L.pillDragging) ? 240 : 190;
  SetLayeredWindowAttributes(L.pill, 0, alpha, LWA_ALPHA);
  InvalidateRect(L.pill, nullptr, TRUE);
}

void setPillVisible(bool vis) {
  L.pillVisible = vis;
  saveSettings();
  if (L.pill) ShowWindow(L.pill, vis ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void stopPicker() {
  if (L.pickerHud) DestroyWindow(L.pickerHud), L.pickerHud = nullptr;
  if (L.picker) DestroyWindow(L.picker), L.picker = nullptr;
}

void startPicker() {
  stopPicker();
  if (L.on) lensOff();
  const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  L.picker = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"FabiocolorHighFrequencyLensPicker", L"",
                             WS_POPUP, vx, vy, vw, vh, L.owner, nullptr, L.inst, nullptr);
  if (!L.picker) return;
  SetLayeredWindowAttributes(L.picker, 0, 1, LWA_ALPHA);
  SetWindowDisplayAffinity(L.picker, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
  ShowWindow(L.picker, SW_SHOW);
  SetForegroundWindow(L.picker);

  MONITORINFO mi{sizeof(mi)};
  POINT pt{};
  GetCursorPos(&pt);
  if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi)) {
    const int dpi = int(GetDpiForWindow(L.picker));
    const int hw = MulDiv(360, dpi, 96), hh = MulDiv(34, dpi, 96);
    const int hx = (mi.rcWork.left + mi.rcWork.right - hw) / 2;
    const int hy = mi.rcWork.top + MulDiv(18, dpi, 96);
    L.pickerHud = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  L"FabiocolorHighFrequencyLensHud", L"", WS_POPUP, hx, hy, hw, hh, L.picker, nullptr, L.inst,
                                  nullptr);
    if (L.pickerHud) {
      SetLayeredWindowAttributes(L.pickerHud, 0, 235, LWA_ALPHA);
      SetWindowDisplayAffinity(L.pickerHud, 0x11);
      ShowWindow(L.pickerHud, SW_SHOWNOACTIVATE);
    }
  }
}

void showContextMenu(POINT p) {
  HMENU menu = CreatePopupMenu();
  wchar_t status[128];
  swprintf_s(status, L"Sigma %.3g px   Gain %.3g   (Ctrl+Alt+Shift+[ ]  - =  0)", L.sigma, L.gain);
  AppendMenuW(menu, MF_STRING, 1, L.on ? L"Turn High frequency OFF\tCtrl+Alt+Shift+H" : L"Turn High frequency ON\tCtrl+Alt+Shift+H");
  AppendMenuW(menu, MF_STRING, 5, L"Pick viewer to inspect...");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status);
  AppendMenuW(menu, MF_STRING, 10, L"Sigma +   (coarser / stains)");
  AppendMenuW(menu, MF_STRING, 11, L"Sigma -   (finer / grain & dust)");
  AppendMenuW(menu, MF_STRING, 12, L"Gain +");
  AppendMenuW(menu, MF_STRING, 13, L"Gain -");
  AppendMenuW(menu, MF_STRING, 14, L"Reset defaults (sigma 6, gain 4)");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (L.pillVisible ? MF_CHECKED : 0), 6, L"Show floating HF button");
  AppendMenuW(menu, MF_STRING, 4, L"Open DPX/EXR file viewer...");
  const bool allUsersRun = hasRunValue(HKEY_LOCAL_MACHINE);
  const bool userRun = hasRunValue(HKEY_CURRENT_USER);
  if (allUsersRun)
    AppendMenuW(menu, MF_STRING | MF_CHECKED | MF_GRAYED, 0, L"Start when signing in (all users)");
  else
    AppendMenuW(menu, MF_STRING | (userRun ? MF_CHECKED : 0), 3, L"Start when signing in");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, 2, L"Quit High frequency view");
  SetForegroundWindow(L.owner);
  const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, L.owner, nullptr);
  DestroyMenu(menu);
  if (cmd == 1) {
    if (L.on) lensOff();
    else lensOnFromButton();
  } else if (cmd == 2) {
    DestroyWindow(L.owner);
  } else if (cmd == 3) {
    setUserAutostart(!userRun);
  } else if (cmd == 4) {
    wchar_t exe[MAX_PATH];
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH))
      ShellExecuteW(nullptr, nullptr, exe, L"--viewer", nullptr, SW_SHOWNORMAL);
  } else if (cmd == 5) {
    startPicker();
  } else if (cmd == 6) {
    setPillVisible(!L.pillVisible);
  } else if (cmd == 10) {
    adjust(KeySigmaUp);
  } else if (cmd == 11) {
    adjust(KeySigmaDown);
  } else if (cmd == 12) {
    adjust(KeyGainUp);
  } else if (cmd == 13) {
    adjust(KeyGainDown);
  } else if (cmd == 14) {
    adjust(KeyDefaults);
  }
}

void createPill() {
  MONITORINFO mi{sizeof(mi)};
  POINT origin{0, 0};
  GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi);
  const int dpi = int(GetDpiForSystem());
  const int pw = MulDiv(68, dpi, 96), ph = MulDiv(28, dpi, 96);
  // Default below top menu/toolbars so it never blocks File menus or tool dropdowns.
  int x = (L.pillX != INT_MIN) ? L.pillX : (mi.rcWork.left + MulDiv(16, dpi, 96));
  int y = (L.pillY != INT_MIN) ? L.pillY : (mi.rcWork.top + MulDiv(76, dpi, 96));
  const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  x = std::clamp(x, vx, vx + std::max(0, vw - pw));
  y = std::clamp(y, vy, vy + std::max(0, vh - ph));

  L.pill = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                           L"FabiocolorHighFrequencyLensPill", L"HF", WS_POPUP, x, y, pw, ph, nullptr, nullptr, L.inst,
                           nullptr);
  if (!L.pill) return;
  SetWindowRgn(L.pill, CreateRoundRectRgn(0, 0, pw + 1, ph + 1, ph, ph), TRUE);
  SetWindowDisplayAffinity(L.pill, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
  updatePillVisual();
  if (L.pillVisible) ShowWindow(L.pill, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK pillProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;  // clicking the button never steals focus from the host program
    case WM_SETCURSOR:
      SetCursor(LoadCursorW(nullptr, L.pillDragging ? IDC_SIZEALL : IDC_HAND));
      return TRUE;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      RECT r{};
      GetClientRect(hwnd, &r);
      paintPill(dc, r.right - r.left, r.bottom - r.top, int(GetDpiForWindow(hwnd)));
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!L.pillHover) {
        L.pillHover = true;
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        updatePillVisual();
      }
      if (L.pillDown) {
        POINT pt{};
        GetCursorPos(&pt);
        const int dx = pt.x - L.pillDownPt.x, dy = pt.y - L.pillDownPt.y;
        if (!L.pillDragging && (std::abs(dx) >= 5 || std::abs(dy) >= 5)) L.pillDragging = true;
        if (L.pillDragging) {
          SetWindowPos(hwnd, HWND_TOPMOST, L.pillStartPos.x + dx, L.pillStartPos.y + dy, 0, 0,
                       SWP_NOSIZE | SWP_NOACTIVATE);
        }
      }
      return 0;
    }
    case WM_MOUSELEAVE:
      L.pillHover = false;
      updatePillVisual();
      return 0;
    case WM_LBUTTONDOWN: {
      L.pillDown = true;
      L.pillDragging = false;
      GetCursorPos(&L.pillDownPt);
      RECT r{};
      GetWindowRect(hwnd, &r);
      L.pillStartPos = {r.left, r.top};
      SetCapture(hwnd);
      return 0;
    }
    case WM_LBUTTONUP: {
      if (!L.pillDown) return 0;
      const bool dragged = L.pillDragging;
      L.pillDown = L.pillDragging = false;
      ReleaseCapture();
      if (dragged) {
        RECT r{};
        GetWindowRect(hwnd, &r);
        L.pillX = r.left;
        L.pillY = r.top;
        saveSettings();
      } else {
        if (L.on) lensOff();
        else lensOnFromButton();
      }
      return 0;
    }
    case WM_RBUTTONUP: {
      POINT pt{};
      GetCursorPos(&pt);
      showContextMenu(pt);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK pickerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SETCURSOR:
      SetCursor(LoadCursorW(nullptr, IDC_CROSS));
      return TRUE;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) stopPicker();
      return 0;
    case WM_RBUTTONDOWN:
      stopPicker();
      return 0;
    case WM_LBUTTONDOWN: {
      POINT pt{};
      GetCursorPos(&pt);
      stopPicker();
      lensOnAtPoint(pt);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- Monitor-accurate video recorder (--record <out.mp4>) ----
// Composites the captured desktop, the GPU High frequency output (respecting popup-menu
// Z-order above L.overlay), the HUD, the floating HF button, and the live mouse cursor.
void recStopIdleCapture() {
  R.cap = Capture();
  R.gpu = Gpu();
  if (R.deskStageDev != L.gpu.dev.Get()) {
    R.deskStage.Reset();
    R.deskStageDev = nullptr;
  }
}

void recStartIdleCapture() {
  if (!R.active || L.on) return;
  recStopIdleCapture();
  if (!findOutput(R.monitor, R.cap)) return;
  if (!gpuInit(R.gpu, R.cap.adapter.Get())) return;
  R.cap.output->DuplicateOutput(R.gpu.dev.Get(), &R.cap.dup);
}

void recCopyDesktop(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* desktop) {
  if (!R.active || !dev || !ctx || !desktop) return;
  D3D11_TEXTURE2D_DESC dd{};
  desktop->GetDesc(&dd);
  if (int(dd.Width) != R.w || int(dd.Height) != R.h || dd.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;
  if (!R.deskStage || R.deskStageDev != dev) {
    R.deskStage.Reset();
    R.deskStageDev = nullptr;
    D3D11_TEXTURE2D_DESC sd = dd;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &R.deskStage))) return;
    R.deskStageDev = dev;
  }
  ctx->CopyResource(R.deskStage.Get(), desktop);
  D3D11_MAPPED_SUBRESOURCE map{};
  if (SUCCEEDED(ctx->Map(R.deskStage.Get(), 0, D3D11_MAP_READ, 0, &map))) {
    const size_t rowBytes = size_t(R.w) * 4;
    for (int y = 0; y < R.h; ++y)
      memcpy(R.deskPixels.data() + size_t(y) * rowBytes, static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch,
             rowBytes);
    ctx->Unmap(R.deskStage.Get(), 0);
    R.haveDesk = true;
  }
}

void recCopyOverlay() {
  if (!R.active || !L.backTex || !L.gpu.dev || !L.gpu.ctx) return;
  D3D11_TEXTURE2D_DESC bd{};
  L.backTex->GetDesc(&bd);
  if (int(bd.Width) <= 0 || int(bd.Height) <= 0) return;
  if (!R.ovStage || R.ovW != int(bd.Width) || R.ovH != int(bd.Height)) {
    R.ovStage.Reset();
    D3D11_TEXTURE2D_DESC sd = bd;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    if (FAILED(L.gpu.dev->CreateTexture2D(&sd, nullptr, &R.ovStage))) return;
    R.ovW = int(bd.Width);
    R.ovH = int(bd.Height);
    R.ovPixels.resize(size_t(R.ovW) * R.ovH * 4);
  }
  L.gpu.ctx->CopyResource(R.ovStage.Get(), L.backTex.Get());
  D3D11_MAPPED_SUBRESOURCE map{};
  if (SUCCEEDED(L.gpu.ctx->Map(R.ovStage.Get(), 0, D3D11_MAP_READ, 0, &map))) {
    const size_t rowBytes = size_t(R.ovW) * 4;
    for (int y = 0; y < R.ovH; ++y)
      memcpy(R.ovPixels.data() + size_t(y) * rowBytes, static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch,
             rowBytes);
    L.gpu.ctx->Unmap(R.ovStage.Get(), 0);
    R.haveOv = true;
  }
}

void recPaintHudToDc(HDC dc, const RECT& r, int dpi, const std::wstring& text) {
  HBRUSH bg = CreateSolidBrush(RGB(24, 24, 24));
  FillRect(dc, &r, bg);
  DeleteObject(bg);
  HFONT font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                           L"Segoe UI");
  HGDIOBJ old = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(235, 235, 235));
  RECT tr = r;
  DrawTextW(dc, text.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  SelectObject(dc, old);
  DeleteObject(font);
}

void recEmitIfDue() {
  if (!R.active || !R.pipeWrite || !R.haveDesk) return;
  const ULONGLONG now = GetTickCount64();
  const std::wstring stopFile = R.outPath + L".stop";
  if ((R.stopAt && now >= R.stopAt) || GetFileAttributesW(stopFile.c_str()) != INVALID_FILE_ATTRIBUTES) {
    DeleteFileW(stopFile.c_str());
    PostMessageW(L.owner, WM_CLOSE, 0, 0);
    return;
  }
  if (now < R.nextEmit) return;
  // 25 fps in real time: after a stall the picture is repeated, so the video never runs fast.
  const ULONGLONG repeats = 1 + (now - R.nextEmit) / 40;
  R.nextEmit += repeats * 40;

  const size_t totalBytes = size_t(R.w) * R.h * 4;
  memcpy(R.dibBits, R.deskPixels.data(), totalBytes);

  // Blit the live High frequency overlay at L.region, skipping any visible window above L.overlay (e.g., popup menus).
  if (L.on && R.haveOv && L.overlay && IsWindowVisible(L.overlay) && L.cap.monitor == R.monitor) {
    std::vector<RECT> occluders;
    for (HWND h = GetWindow(L.overlay, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV)) {
      if (h == L.hud || h == L.pill || h == L.picker || h == L.pickerHud || h == L.owner) continue;
      if (!IsWindowVisible(h) || IsIconic(h)) continue;
      const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
      if (ex & WS_EX_TRANSPARENT) continue;
      RECT wr{};
      if (GetWindowRect(h, &wr) && wr.right > wr.left && wr.bottom > wr.top) {
        RECT inter{};
        if (IntersectRect(&inter, &wr, &L.region)) occluders.push_back(inter);
      }
    }
    const int ox = L.region.left - R.desktop.left;
    const int oy = L.region.top - R.desktop.top;
    const int cw = std::min(R.ovW, R.w - ox);
    const int ch = std::min(R.ovH, R.h - oy);
    for (int y = std::max(0, -oy); y < ch; ++y) {
      const int sy = oy + y;
      const int screenY = R.desktop.top + sy;
      uint8_t* dstRow = R.dibBits + (size_t(sy) * R.w + ox) * 4;
      const uint8_t* srcRow = R.ovPixels.data() + size_t(y) * R.ovW * 4;
      if (occluders.empty()) {
        const int x0 = std::max(0, -ox);
        memcpy(dstRow + size_t(x0) * 4, srcRow + size_t(x0) * 4, size_t(cw - x0) * 4);
      } else {
        for (int x = std::max(0, -ox); x < cw; ++x) {
          const int screenX = R.desktop.left + ox + x;
          bool blocked = false;
          for (const RECT& oc : occluders) {
            if (screenX >= oc.left && screenX < oc.right && screenY >= oc.top && screenY < oc.bottom) {
              blocked = true;
              break;
            }
          }
          if (!blocked) memcpy(dstRow + size_t(x) * 4, srcRow + size_t(x) * 4, 4);
        }
      }
    }
  }

  // Draw HUD if visible.
  if (L.hud && IsWindowVisible(L.hud)) {
    RECT hr{};
    if (GetWindowRect(L.hud, &hr)) {
      RECT dr{hr.left - R.desktop.left, hr.top - R.desktop.top, hr.right - R.desktop.left, hr.bottom - R.desktop.top};
      recPaintHudToDc(R.dibDc, dr, int(GetDpiForWindow(L.hud)), L.hudText);
    }
  }

  // Draw the floating HF button if visible.
  if (L.pill && IsWindowVisible(L.pill)) {
    RECT pr{};
    if (GetWindowRect(L.pill, &pr)) {
      const int pw = pr.right - pr.left, ph = pr.bottom - pr.top;
      const int px = pr.left - R.desktop.left, py = pr.top - R.desktop.top;
      SaveDC(R.dibDc);
      HRGN rgn = CreateRoundRectRgn(px, py, px + pw + 1, py + ph + 1, ph, ph);
      SelectClipRgn(R.dibDc, rgn);
      SetViewportOrgEx(R.dibDc, px, py, nullptr);
      paintPill(R.dibDc, pw, ph, int(GetDpiForWindow(L.pill)));
      RestoreDC(R.dibDc, -1);
      DeleteObject(rgn);
    }
  }

  // Draw live mouse cursor.
  CURSORINFO ci{sizeof(ci)};
  if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor) {
    ICONINFO ii{};
    int hx = 0, hy = 0;
    if (GetIconInfo(ci.hCursor, &ii)) {
      hx = int(ii.xHotspot);
      hy = int(ii.yHotspot);
      if (ii.hbmColor) DeleteObject(ii.hbmColor);
      if (ii.hbmMask) DeleteObject(ii.hbmMask);
    }
    DrawIconEx(R.dibDc, ci.ptScreenPos.x - R.desktop.left - hx, ci.ptScreenPos.y - R.desktop.top - hy, ci.hCursor, 0, 0, 0,
               nullptr, DI_NORMAL);
  }

  for (ULONGLONG i = 0; i < repeats; ++i) {
    DWORD written = 0;
    const uint8_t* ptr = R.dibBits;
    size_t rem = totalBytes;
    while (rem > 0) {
      const DWORD chunk = DWORD(std::min<size_t>(rem, 4 * 1024 * 1024));
      if (!WriteFile(R.pipeWrite, ptr, chunk, &written, nullptr) || written == 0) return;
      ptr += written;
      rem -= written;
    }
  }
}

void recTickIdle() {
  if (!R.active || L.on) return;
  if (!R.cap.dup) recStartIdleCapture();
  if (R.cap.dup) {
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    const HRESULT hr = R.cap.dup->AcquireNextFrame(16, &info, &res);
    if (SUCCEEDED(hr)) {
      ComPtr<ID3D11Texture2D> desktop;
      if (info.LastPresentTime.QuadPart != 0 && SUCCEEDED(res.As(&desktop)))
        recCopyDesktop(R.gpu.dev.Get(), R.gpu.ctx.Get(), desktop.Get());
      R.cap.dup->ReleaseFrame();
    } else if (hr != DXGI_ERROR_WAIT_TIMEOUT) {
      R.cap.dup.Reset();
    }
  } else {
    Sleep(16);
  }
  recEmitIfDue();
}

bool recStart(const wchar_t* outPath, int seconds) {
  POINT origin{0, 0};
  R.monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  Capture probe;
  if (!findOutput(R.monitor, probe)) return false;
  R.desktop = probe.desktop;
  R.w = R.desktop.right - R.desktop.left;
  R.h = R.desktop.bottom - R.desktop.top;
  if (R.w <= 0 || R.h <= 0) return false;
  R.deskPixels.resize(size_t(R.w) * R.h * 4, 0);

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = R.w;
  bi.bmiHeader.biHeight = -R.h;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  R.dibDc = CreateCompatibleDC(nullptr);
  void* bits = nullptr;
  R.dibBmp = CreateDIBSection(R.dibDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!R.dibBmp || !bits) return false;
  R.dibBits = static_cast<uint8_t*>(bits);
  R.dibOld = SelectObject(R.dibDc, R.dibBmp);

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE pipeRead = nullptr, pipeWrite = nullptr;
  if (!CreatePipe(&pipeRead, &pipeWrite, &sa, 8 * 1024 * 1024)) return false;
  SetHandleInformation(pipeWrite, HANDLE_FLAG_INHERIT, 0);

  wchar_t cmd[1024];
  swprintf_s(cmd,
             L"ffmpeg.exe -y -loglevel error -f rawvideo -pix_fmt bgra -s %dx%d -r 25 -i - "
             L"-c:v libx264 -pix_fmt yuv420p -preset veryfast -crf 20 -movflags +faststart \"%s\"",
             R.w, R.h, outPath);
  STARTUPINFOW si{sizeof(si)};
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdInput = pipeRead;
  si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(pipeRead);
  if (!ok) {
    CloseHandle(pipeWrite);
    return false;
  }
  CloseHandle(pi.hThread);
  R.pipeWrite = pipeWrite;
  R.proc = pi.hProcess;
  R.outPath = outPath;
  R.active = true;
  R.nextEmit = GetTickCount64();
  R.stopAt = seconds > 0 ? (GetTickCount64() + ULONGLONG(seconds) * 1000) : 0;
  recStartIdleCapture();
  return true;
}

void recStop() {
  if (!R.active) return;
  R.active = false;
  recStopIdleCapture();
  R.ovStage.Reset();
  R.deskStage.Reset();
  R.deskStageDev = nullptr;
  if (R.pipeWrite) CloseHandle(R.pipeWrite), R.pipeWrite = nullptr;
  if (R.proc) {
    WaitForSingleObject(R.proc, 15000);
    CloseHandle(R.proc);
    R.proc = nullptr;
  }
  if (R.dibDc) {
    if (R.dibOld) SelectObject(R.dibDc, R.dibOld), R.dibOld = nullptr;
    if (R.dibBmp) DeleteObject(R.dibBmp), R.dibBmp = nullptr;
    DeleteDC(R.dibDc);
    R.dibDc = nullptr;
    R.dibBits = nullptr;
  }
}

LRESULT CALLBACK ownerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_HOTKEY:
      if (wp == KeyToggle) {
        if (L.on) lensOff();
        else lensOn();
      } else if (L.on) {
        adjust(int(wp));
      }
      return 0;
    case kTrayMessage:
      if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) {
        POINT p;
        GetCursorPos(&p);
        showContextMenu(p);
      }
      return 0;
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      stopPicker();
      lensOff();
      if (L.pill) DestroyWindow(L.pill), L.pill = nullptr;
      recStop();
      trayIcon(false);
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK overlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_ERASEBKGND) return 1;
  if (msg == WM_PAINT && (hwnd == L.hud || hwnd == L.pickerHud)) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT r;
    GetClientRect(hwnd, &r);
    const std::wstring text = (hwnd == L.pickerHud) ? L"Click any viewer to inspect (Esc to cancel)" : L.hudText;
    recPaintHudToDc(dc, r, int(GetDpiForWindow(hwnd)), text);
    EndPaint(hwnd, &ps);
    return 0;
  }
  if (msg == WM_PAINT) {
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);
    EndPaint(hwnd, &ps);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

namespace hfview {

int runLens(HINSTANCE inst, const wchar_t* recordPath, int recordSeconds) {
  HANDLE once = CreateMutexW(nullptr, TRUE, L"Fabiocolor.HighFrequencyLens");
  if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;  // already in the notification area
  L.inst = inst;
  loadSettings();
  W.thread = std::thread(watcherThread);

  WNDCLASSEXW wc{sizeof(wc)};
  wc.hInstance = inst;
  wc.lpfnWndProc = ownerProc;
  wc.lpszClassName = L"FabiocolorHighFrequencyLensOwner";
  RegisterClassExW(&wc);
  wc.lpfnWndProc = overlayProc;
  wc.lpszClassName = L"FabiocolorHighFrequencyLens";
  RegisterClassExW(&wc);
  wc.lpszClassName = L"FabiocolorHighFrequencyLensHud";
  RegisterClassExW(&wc);
  wc.lpfnWndProc = pillProc;
  wc.lpszClassName = L"FabiocolorHighFrequencyLensPill";
  RegisterClassExW(&wc);
  wc.lpfnWndProc = pickerProc;
  wc.lpszClassName = L"FabiocolorHighFrequencyLensPicker";
  RegisterClassExW(&wc);

  L.owner = CreateWindowExW(0, L"FabiocolorHighFrequencyLensOwner", L"High frequency lens", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                            inst, nullptr);
  const bool hotkey = RegisterHotKey(L.owner, KeyToggle, kHotkeyMods | MOD_NOREPEAT, 'H') != FALSE;
  trayIcon(true);
  if (!hotkey) trayHotkeyTaken();  // the floating button and the tray menu still work
  createPill();
  if (recordPath && *recordPath) recStart(recordPath, recordSeconds);

  MSG m;
  for (;;) {
    if (L.on || R.active) {
      int drained = 0;
      while (drained < 64 && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        ++drained;
        if (m.message == WM_QUIT) goto done;
        TranslateMessage(&m);
        DispatchMessageW(&m);
      }
      if (L.on) frame();  // paced by the capture's 8 ms wait
      else if (R.active) recTickIdle();
    } else {
      if (GetMessageW(&m, nullptr, 0, 0) <= 0) break;
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
  }
done:
  UnregisterHotKey(L.owner, KeyToggle);
  recStop();
  L.lastElement.Reset();
  stopWatcher();
  if (once) ReleaseMutex(once), CloseHandle(once);
  return 0;
}

int lensSelfTest(int argc, wchar_t** argv) {
  if (argc != 8) return 2;
  const int w = _wtoi(argv[3]), h = _wtoi(argv[4]);
  const double sigma = _wtof(argv[5]), gain = _wtof(argv[6]);
  if (w <= 0 || h <= 0) return 2;
  std::vector<float> rgb(size_t(w) * h * 3), rgba(size_t(w) * h * 4, 1.f);
  std::ifstream in(argv[2], std::ios::binary);
  if (!in.read(reinterpret_cast<char*>(rgb.data()), std::streamsize(rgb.size() * 4))) return 1;
  for (size_t p = 0; p < size_t(w) * h; ++p)
    for (int k = 0; k < 3; ++k) rgba[p * 4 + k] = rgb[p * 3 + k];

  Gpu g;
  ComPtr<ID3D11Texture2D> src, dst, staging;
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11RenderTargetView> rtv;
  if (!gpuInit(g, nullptr) ||
      !makeTexture(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_SHADER_RESOURCE, rgba.data(), UINT(w) * 16, src) ||
      !makeTexture(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET, nullptr, 0, dst) ||
      FAILED(g.dev->CreateShaderResourceView(src.Get(), nullptr, &srv)) ||
      FAILED(g.dev->CreateRenderTargetView(dst.Get(), nullptr, &rtv)) || !gpuFilter(g, srv.Get(), 0, 0, w, h, sigma, gain, rtv.Get())) {
    std::fprintf(stderr, "%s\n", g.error.c_str());
    return 1;
  }
  D3D11_TEXTURE2D_DESC td{};
  dst->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  D3D11_MAPPED_SUBRESOURCE map{};
  if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &staging))) return 1;
  g.ctx->CopyResource(staging.Get(), dst.Get());
  if (FAILED(g.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return 1;
  for (int y = 0; y < h; ++y) {
    const float* row = reinterpret_cast<const float*>(static_cast<const char*>(map.pData) + size_t(y) * map.RowPitch);
    for (int x = 0; x < w; ++x)
      for (int k = 0; k < 3; ++k) rgb[(size_t(y) * w + x) * 3 + k] = row[x * 4 + k];
  }
  g.ctx->Unmap(staging.Get(), 0);
  std::ofstream(argv[7], std::ios::binary).write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size() * 4));
  return 0;
}

int lensProbe() {
  POINT origin{0, 0};
  Capture c;
  Gpu g;
  if (!findOutput(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), c)) {
    std::printf("capture=no reason=no-output\n");
    return 1;
  }
  if (!gpuInit(g, c.adapter.Get())) {
    std::printf("capture=no reason=device\n");
    return 1;
  }
  const HRESULT hr = c.output->DuplicateOutput(g.dev.Get(), &c.dup);
  if (FAILED(hr)) {
    std::printf("capture=no reason=duplication hresult=0x%08lx\n", static_cast<unsigned long>(hr));
    return 1;
  }
  DXGI_OUTDUPL_DESC d{};
  c.dup->GetDesc(&d);
  std::printf("capture=yes width=%u height=%u format=%d bgra8=%d\n", d.ModeDesc.Width, d.ModeDesc.Height, int(d.ModeDesc.Format),
              int(d.ModeDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM));
  std::fflush(stdout);
  return 0;
}

}  // namespace hfview
