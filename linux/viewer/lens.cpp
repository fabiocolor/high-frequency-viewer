// High frequency lens for Linux: the High frequency view (spec v1) over another program's own
// viewer, display only. The Linux counterpart of windows/viewer/lens.cpp.
//
// Works on X11 and, for programs that run through XWayland (Resolve, Nuke and Natron do), on
// Wayland desktops. The program's window is read through the Composite extension, which gives
// that window's own picture without whatever lies over it, so the view never filters itself.
// OpenGL filters it into a window with an empty input shape: every click, pen stroke and key goes
// to the program. The window sits directly above the program's window, below its menus and
// dialogs, and is cut open where another window is in front.
// Nothing is read from or written to the program, its project or its renders, and no code runs
// inside it.
//
// The viewer is the program's own viewer window where it has one; otherwise the user drags a box
// round it once per program, remembered relative to the window's edges.
//
// The picture is what the program shows: 8-bit (10-bit on a 30-bit X display), after its zoom and
// display transform. Sigma is in screen pixels.
#define GL_GLEXT_PROTOTYPES
#include "lens.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>
#include <glib-unix.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

#include "filter.h"

namespace {

using namespace hfview;

const double kSigmaDefault = 6, kGainDefault = 4, kMaxScreenSigma = 100;

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Rect& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
  bool operator!=(const Rect& o) const { return !(*this == o); }
  bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};
Rect intersect(const Rect& a, const Rect& b) {
  const int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  return {x, y, std::max(0, std::min(a.x + a.w, b.x + b.w) - x), std::max(0, std::min(a.y + a.h, b.y + b.h) - y)};
}

struct Lens {
  LensCallbacks cb;
  Display* d = nullptr;
  Window root = 0;
  bool wayland = false, hotkeyOk = false;
  double sigma = kSigmaDefault, gain = kGainDefault;
  int damageEvent = 0;

  bool on = false, visible = false, dirty = false;
  Window frame = 0, client = 0, child = 0;  // the root's child, the program's window in it, its viewer window
  std::string lastClass;
  Window lastFrame = 0;
  int insets[4] = {0, 0, 0, 0};
  bool boxed = false;
  Rect region, frameRect;
  int border = 0, depth = 0;
  Damage damage = 0;
  Pixmap pixmap = 0;
  XImage* image = nullptr;
  XShmSegmentInfo shm{};
  gint64 nextTrack = 0;
  guint timer = 0;
  std::vector<Rect> holes;

  EGLDisplay egl = EGL_NO_DISPLAY;
  EGLContext ctx = EGL_NO_CONTEXT;
  EGLConfig config = nullptr;
  XVisualInfo* visual = nullptr;
  Colormap colormap = 0;
  Window overlay = 0;
  EGLSurface surface = EGL_NO_SURFACE;
  Filter filter;
  GLuint texture = 0;
  int texW = 0, texH = 0;

  bool picking = false, dragging = false;
  Window band[4] = {0, 0, 0, 0};
  int px = 0, py = 0;
} L;

// Windows of other programs come and go while they are being asked about; errors about them are expected.
int gError = 0;
int onError(Display*, XErrorEvent* e) { return gError = e->error_code, 0; }

// ---- Asking X about windows ----
Atom atom(const char* name) { return XInternAtom(L.d, name, False); }

std::vector<unsigned long> property(Window w, const char* name, Atom type) {
  Atom t = 0;
  int format = 0;
  unsigned long n = 0, left = 0;
  unsigned char* data = nullptr;
  std::vector<unsigned long> out;
  if (XGetWindowProperty(L.d, w, atom(name), 0, 64, False, type, &t, &format, &n, &left, &data) == Success && data && format == 32)
    out.assign(reinterpret_cast<unsigned long*>(data), reinterpret_cast<unsigned long*>(data) + n);
  if (data) XFree(data);
  return out;
}
bool hasAtom(Window w, const char* name, const char* value) {
  const auto v = property(w, name, XA_ATOM);
  return std::find(v.begin(), v.end(), atom(value)) != v.end();
}

// Bottom to top.
std::vector<Window> childrenOf(Window w) {
  Window r = 0, p = 0, *c = nullptr;
  unsigned n = 0;
  std::vector<Window> out;
  if (XQueryTree(L.d, w, &r, &p, &c, &n) && c) out.assign(c, c + n);
  if (c) XFree(c);
  return out;
}

// Mapped, with a picture. The rectangle is the inside of the window in root coordinates.
bool shown(Window w, Rect& r, XWindowAttributes& a) {
  if (!XGetWindowAttributes(L.d, w, &a) || a.map_state != IsViewable || a.c_class != InputOutput) return false;
  Window c = 0;
  if (!XTranslateCoordinates(L.d, w, L.root, 0, 0, &r.x, &r.y, &c)) return false;
  r.w = a.width, r.h = a.height;
  return true;
}
bool shown(Window w, Rect& r) {
  XWindowAttributes a;
  return shown(w, r, a);
}

// The program's own window inside the window manager's frame (the same window when there is no frame).
Window clientOf(Window w, int level = 0) {
  if (!property(w, "WM_STATE", AnyPropertyType).empty()) return w;
  if (level < 4)
    for (Window c : childrenOf(w))
      if (Window found = clientOf(c, level + 1)) return found;
  return level ? 0 : w;
}

std::string classOf(Window w) {
  XClassHint h{};
  std::string s;
  if (XGetClassHint(L.d, w, &h)) {
    if (h.res_class) s = h.res_class;
    if (h.res_name) XFree(h.res_name);
    if (h.res_class) XFree(h.res_class);
  }
  for (char& c : s)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') c = '_';
  return s.empty() ? "unknown" : s;
}

bool ours(Window w) {
  if (w == L.overlay) return true;
  for (Window b : L.band)
    if (b && w == b) return true;
  const auto pid = property(w, "_FABIOCOLOR_HFV", XA_CARDINAL);  // set on the button and labels (app.cpp)
  return !pid.empty();
}

struct Program {
  Window frame = 0, client = 0;
  Rect rect;  // of the client
};

bool programAt(Window w, Program& p) {
  Rect r;
  XWindowAttributes a;
  if (ours(w) || !shown(w, r, a) || a.override_redirect || r.w < 300 || r.h < 200) return false;
  const Window c = clientOf(w);
  if (hasAtom(c, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP") || hasAtom(c, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DOCK"))
    return false;
  if (c != w && !shown(c, r)) return false;
  p = {w, c, r};
  return true;
}

// The program window at a point, or the active one, or the topmost.
bool findProgram(Program& out, const int* x, const int* y) {
  auto all = childrenOf(L.root);
  std::reverse(all.begin(), all.end());
  Program p;
  if (x) {
    for (Window w : all)
      if (programAt(w, p) && p.rect.contains(*x, *y)) return out = p, true;
    return false;
  }
  const auto active = property(L.root, "_NET_ACTIVE_WINDOW", XA_WINDOW);
  bool found = false;
  for (Window w : all) {
    if (!programAt(w, p)) continue;
    if (!active.empty() && p.client == active[0]) return out = p, true;
    if (!found || (w == L.lastFrame && active.empty())) out = p, found = true;
  }
  return found;
}

// The program's own viewer window: the innermost one at the point, or the largest one, preferring
// the upper half (viewers sit above node graphs and timelines).
void leaves(Window w, std::vector<std::pair<Window, Rect>>& out, int level = 0) {
  Rect r;
  bool any = false;
  for (Window c : childrenOf(w)) {
    if (!shown(c, r) || r.w < 200 || r.h < 150) continue;
    any = true;
    if (level < 24) leaves(c, out, level + 1);
  }
  if (!any && level && shown(w, r)) out.push_back({w, r});
}
Window viewerIn(const Program& p, const int* x, const int* y) {
  std::vector<std::pair<Window, Rect>> all;
  leaves(p.client, all);
  const double whole = double(p.rect.w) * p.rect.h;
  Window best = 0;
  double score = 0;
  for (auto& [w, r] : all) {
    const double area = double(r.w) * r.h;
    if (area > whole * 0.98) continue;  // the program's whole interface in one window
    if (x && !r.contains(*x, *y)) continue;
    if (!x && (r.w < 300 || r.h < 180 || area < whole / 12)) continue;
    const double s = area * (r.y + r.h / 2 < p.rect.y + p.rect.h / 2 ? 4 : 1);
    if (s > score) score = s, best = w;
  }
  return best;
}

// ---- Remembered boxes ----
bool loadBox(const std::string& cls, int b[4]) {
  return std::sscanf(settingGet("boxes", cls.c_str(), "").c_str(), "%d,%d,%d,%d", &b[0], &b[1], &b[2], &b[3]) == 4;
}
void saveBox(const std::string& cls, const Rect& r, const Rect& c) {
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%d,%d,%d,%d", r.x - c.x, r.y - c.y, c.x + c.w - r.x - r.w, c.y + c.h - r.y - r.h);
  settingSet("boxes", cls.c_str(), buf);
}
Rect boxIn(const int b[4], const Rect& c) { return {c.x + b[0], c.y + b[1], c.w - b[0] - b[2], c.h - b[1] - b[3]}; }

// ---- Picture of the program's window ----
void freeImage() {
  if (!L.image) return;
  XShmDetach(L.d, &L.shm);
  XSync(L.d, False);
  L.image->data = nullptr;
  XDestroyImage(L.image);
  shmdt(L.shm.shmaddr);
  L.image = nullptr;
}
bool makeImage(int w, int h) {
  if (L.image && L.image->width == w && L.image->height == h) return true;
  freeImage();
  XWindowAttributes a;
  if (!XGetWindowAttributes(L.d, L.frame, &a)) return false;
  L.depth = a.depth;
  XImage* i = XShmCreateImage(L.d, a.visual, unsigned(a.depth), ZPixmap, nullptr, &L.shm, unsigned(w), unsigned(h));
  if (!i) return false;
  L.shm.shmid = shmget(IPC_PRIVATE, size_t(i->bytes_per_line) * h, IPC_CREAT | 0600);
  L.shm.shmaddr = i->data = L.shm.shmid < 0 ? reinterpret_cast<char*>(-1) : static_cast<char*>(shmat(L.shm.shmid, nullptr, 0));
  L.shm.readOnly = False;
  if (i->data == reinterpret_cast<char*>(-1) || i->bits_per_pixel != 32) {
    i->data = nullptr;
    XDestroyImage(i);
    if (L.shm.shmid >= 0) shmctl(L.shm.shmid, IPC_RMID, nullptr);
    return false;
  }
  XShmAttach(L.d, &L.shm);
  XSync(L.d, False);
  shmctl(L.shm.shmid, IPC_RMID, nullptr);  // goes away with the last user
  L.image = i;
  return true;
}

bool grab() {
  if (!L.pixmap) L.pixmap = XCompositeNameWindowPixmap(L.d, L.frame);
  if (!makeImage(L.region.w, L.region.h)) return false;
  gError = 0;
  const Bool ok = XShmGetImage(L.d, L.pixmap, L.image, L.region.x - L.frameRect.x + L.border, L.region.y - L.frameRect.y + L.border, AllPlanes);
  if (ok && !gError) return true;
  XFreePixmap(L.d, L.pixmap);  // the window was resized or mapped again: it has a new pixmap
  L.pixmap = 0;
  return false;
}

// ---- The overlay window ----
bool eglStart(std::string& error) {
  L.egl = eglGetPlatformDisplay(EGL_PLATFORM_X11_KHR, L.d, nullptr);
  if (L.egl == EGL_NO_DISPLAY || !eglInitialize(L.egl, nullptr, nullptr)) return error = "EGL is not available on this display", false;
  eglBindAPI(EGL_OPENGL_API);
  const EGLint want[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig list[256];
  EGLint n = 0;
  eglChooseConfig(L.egl, want, list, 256, &n);
  const int rootDepth = DefaultDepth(L.d, DefaultScreen(L.d));
  for (int i = 0; i < n; ++i) {
    EGLint id = 0;
    eglGetConfigAttrib(L.egl, list[i], EGL_NATIVE_VISUAL_ID, &id);
    XVisualInfo t{};
    t.visualid = VisualID(id);
    int m = 0;
    XVisualInfo* v = id ? XGetVisualInfo(L.d, VisualIDMask, &t, &m) : nullptr;
    if (!v) continue;
    if (!L.visual || (v->depth == rootDepth && L.visual->depth != rootDepth)) {
      if (L.visual) XFree(L.visual);
      L.visual = v, L.config = list[i];
    } else {
      XFree(v);
    }
  }
  if (!L.visual) return error = "no OpenGL window format", false;
  const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
  L.ctx = eglCreateContext(L.egl, L.config, EGL_NO_CONTEXT, attr);
  if (L.ctx == EGL_NO_CONTEXT) return error = "OpenGL 3.3 is not available", false;
  L.colormap = XCreateColormap(L.d, L.root, L.visual->visual, AllocNone);
  return true;
}

bool makeOverlay() {
  XSetWindowAttributes a{};
  a.override_redirect = True;
  a.colormap = L.colormap;
  a.background_pixmap = None;
  a.border_pixel = 0;
  a.event_mask = ExposureMask;  // without a compositor, what was under a label or window must be drawn again
  L.overlay = XCreateWindow(L.d, L.root, L.region.x, L.region.y, unsigned(L.region.w), unsigned(L.region.h), 0, L.visual->depth, InputOutput,
                            L.visual->visual, CWOverrideRedirect | CWColormap | CWBackPixmap | CWBorderPixel | CWEventMask, &a);
  XStoreName(L.d, L.overlay, "High frequency view");
  XShapeCombineRectangles(L.d, L.overlay, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);  // takes no input
  XSync(L.d, False);
  L.surface = eglCreatePlatformWindowSurface(L.egl, L.config, &L.overlay, nullptr);
  if (L.surface == EGL_NO_SURFACE || !eglMakeCurrent(L.egl, L.surface, L.surface, L.ctx)) return false;
  eglSwapInterval(L.egl, 0);
  if (!L.texture) {
    std::string error;
    if (!L.filter.init(error)) return L.cb.message("The graphics filter could not start: " + error), false;
    glGenTextures(1, &L.texture);
  }
  return true;
}

void draw() {
  if (!grab()) return;  // again on the next step
  L.dirty = false;
  const int w = L.region.w, h = L.region.h;
  const bool ten = L.depth == 30;
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, L.texture);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, L.image->bytes_per_line / 4);
  const GLenum type = ten ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_INT_8_8_8_8_REV;
  if (L.texW != w || L.texH != h) {
    glTexImage2D(GL_TEXTURE_2D, 0, ten ? GL_RGB10_A2 : GL_RGBA8, w, h, 0, GL_BGRA, type, L.image->data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    L.texW = w, L.texH = h;
  } else {
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, type, L.image->data);
  }
  L.filter.draw(L.texture, w, h, std::min(kMaxScreenSigma, L.sigma), L.gain, 0, true);
  eglSwapBuffers(L.egl, L.surface);
}

void hud() {
  char buf[120];
  std::snprintf(buf, sizeof(buf), "High frequency   sigma %.3g screen px   gain %.3g", L.sigma, L.gain);
  L.cb.hud(buf, L.region.x + L.region.w / 2, L.region.y + 12);
}

void setVisible(bool v) {
  if (v == L.visible) return;
  L.visible = v;
  if (v) {
    XMapWindow(L.d, L.overlay);
    L.dirty = true;
    hud();
  } else {
    XUnmapWindow(L.d, L.overlay);
    L.cb.hud("", 0, 0);
  }
}

// Follows the program's window: moved, resized, covered, minimised, closed. False when it is gone.
bool track() {
  XWindowAttributes a;
  Rect f, c;
  if (!XGetWindowAttributes(L.d, L.frame, &a)) return false;
  if (a.map_state != IsViewable) return setVisible(false), true;
  if (!shown(L.frame, f, a) || !shown(L.client, c)) return true;
  if (f.w != L.frameRect.w || f.h != L.frameRect.h) {
    if (L.pixmap) XFreePixmap(L.d, L.pixmap), L.pixmap = 0;
    L.dirty = true;
  }
  L.frameRect = f;
  L.border = a.border_width;
  Rect r = c;
  if (L.child && !shown(L.child, r)) {
    XWindowAttributes ca;
    if (!XGetWindowAttributes(L.d, L.child, &ca)) return false;  // the viewer was closed
    return setVisible(false), true;                              // or is on another tab
  }
  if (L.boxed) r = boxIn(L.insets, c);
  const Rect screen{0, 0, DisplayWidth(L.d, DefaultScreen(L.d)), DisplayHeight(L.d, DefaultScreen(L.d))};
  r = intersect(intersect(r, f), screen);
  // On Wayland an X window cannot see the desktop's other windows, so the view shows only while an
  // X program has the focus.
  const auto active = property(L.root, "_NET_ACTIVE_WINDOW", XA_WINDOW);
  const bool away = L.wayland && (active.empty() || !active[0]);
  if (r.w < 32 || r.h < 32 || away || hasAtom(L.client, "_NET_WM_STATE", "_NET_WM_STATE_HIDDEN")) return setVisible(false), true;
  if (r != L.region) {
    XMoveResizeWindow(L.d, L.overlay, r.x, r.y, unsigned(r.w), unsigned(r.h));
    L.region = r;
    L.dirty = true;
  }
  // Directly above the program's window, below its menus and dialogs; open where a window is in front.
  const auto all = childrenOf(L.root);
  const auto at = std::find(all.begin(), all.end(), L.frame);
  if (at == all.end()) return false;
  if (at + 1 == all.end() || *(at + 1) != L.overlay) {
    XWindowChanges wc{};
    wc.sibling = L.frame;
    wc.stack_mode = Above;
    XConfigureWindow(L.d, L.overlay, CWSibling | CWStackMode, &wc);
  }
  std::vector<Rect> holes;
  for (auto w = at + 1; w != all.end(); ++w) {
    Rect o;
    XWindowAttributes oa;
    if (ours(*w) || !shown(*w, o, oa)) continue;
    if (oa.override_redirect && o.w >= screen.w && o.h >= screen.h) continue;  // a desktop's own full-screen layer
    o = intersect(o, r);
    if (o.w && o.h) holes.push_back({o.x - r.x, o.y - r.y, o.w, o.h});
  }
  if (holes != L.holes || L.dirty) {
    L.holes = holes;
    XRectangle whole{0, 0, static_cast<unsigned short>(r.w), static_cast<unsigned short>(r.h)};
    XShapeCombineRectangles(L.d, L.overlay, ShapeBounding, 0, 0, &whole, 1, ShapeSet, Unsorted);
    std::vector<XRectangle> cut;
    for (const Rect& h : holes)
      cut.push_back({short(h.x), short(h.y), static_cast<unsigned short>(h.w), static_cast<unsigned short>(h.h)});
    if (!cut.empty()) XShapeCombineRectangles(L.d, L.overlay, ShapeBounding, 0, 0, cut.data(), int(cut.size()), ShapeSubtract, Unsorted);
  }
  setVisible(true);
  return true;
}

// ---- Keys. Ctrl+Alt+Shift, as on Windows, with and without Caps Lock and Num Lock. ----
bool grabKey(KeySym k, bool on) {
  const KeyCode code = XKeysymToKeycode(L.d, k);
  if (!code) return false;
  gError = 0;
  for (unsigned lock : {0u, unsigned(LockMask), unsigned(Mod2Mask), unsigned(LockMask | Mod2Mask)}) {
    const unsigned mods = ControlMask | Mod1Mask | ShiftMask | lock;
    if (on) XGrabKey(L.d, code, mods, L.root, False, GrabModeAsync, GrabModeAsync);
    else XUngrabKey(L.d, code, mods, L.root);
  }
  XSync(L.d, False);
  return !gError;
}
const std::pair<KeySym, Key> kKeys[] = {{XK_bracketleft, SigmaDown}, {XK_bracketright, SigmaUp}, {XK_minus, GainDown}, {XK_equal, GainUp}, {XK_0, Defaults}};

// ---- On ----
void pump();
gboolean onTimer(gpointer) {
  pump();
  if (!L.on) return L.timer = 0, G_SOURCE_REMOVE;
  const gint64 now = g_get_monotonic_time();
  if (now >= L.nextTrack) {
    L.nextTrack = now + 50000;
    if (!track()) return L.timer = 0, lensOff(), G_SOURCE_REMOVE;
  }
  if (L.dirty && L.visible) draw();
  XFlush(L.d);
  return G_SOURCE_CONTINUE;
}

void start(const Program& p, Window child, const int* box) {
  lensOff();
  L.on = true;
  L.frame = p.frame, L.client = p.client, L.child = child;
  L.lastFrame = p.frame, L.lastClass = classOf(p.client);
  L.boxed = box != nullptr;
  if (box) std::copy(box, box + 4, L.insets);
  XWindowAttributes a{};
  shown(L.frame, L.frameRect, a);
  L.border = a.border_width;
  L.region = p.rect;
  if (child) shown(child, L.region);
  if (box) L.region = boxIn(box, p.rect);
  L.region = intersect(L.region, L.frameRect);
  if (L.region.w < 32 || L.region.h < 32 || !makeOverlay()) {
    lensOff();
    L.cb.message("The view could not start over this window.");
    return;
  }
  XCompositeRedirectWindow(L.d, L.frame, CompositeRedirectAutomatic);
  L.damage = XDamageCreate(L.d, L.frame, XDamageReportNonEmpty);
  for (auto& k : kKeys) grabKey(k.first, true);
  L.dirty = true;
  L.nextTrack = 0;
  L.timer = g_timeout_add(12, onTimer, nullptr);
  L.cb.changed();
}

void startOn(const Program& p, const int* x, const int* y) {
  int b[4];
  if (loadBox(classOf(p.client), b)) {
    const Rect r = boxIn(b, p.rect);
    if (r.w >= 100 && r.h >= 80) return start(p, 0, b);
  }
  if (Window v = viewerIn(p, x, y)) return start(p, v, nullptr);
  L.lastClass = classOf(p.client);
  lensPick();
}

// ---- Picking: click a viewer, or drag a box ----
void showBand(const Rect& r) {
  const Rect side[4] = {{r.x, r.y, r.w, 2}, {r.x, r.y + r.h - 2, r.w, 2}, {r.x, r.y, 2, r.h}, {r.x + r.w - 2, r.y, 2, r.h}};
  for (int i = 0; i < 4; ++i) {
    if (!L.band[i]) {
      XSetWindowAttributes a{};
      a.override_redirect = True;
      XColor c{};
      c.red = 0x3838, c.green = 0xd6d6, c.blue = 0xaeae, c.flags = DoRed | DoGreen | DoBlue;
      XAllocColor(L.d, DefaultColormap(L.d, DefaultScreen(L.d)), &c);
      a.background_pixel = c.pixel;
      L.band[i] = XCreateWindow(L.d, L.root, 0, 0, 1, 1, 0, CopyFromParent, InputOutput, nullptr, CWOverrideRedirect | CWBackPixel, &a);
    }
    XMoveResizeWindow(L.d, L.band[i], side[i].x, side[i].y, unsigned(std::max(1, side[i].w)), unsigned(std::max(1, side[i].h)));
    XMapRaised(L.d, L.band[i]);
  }
}
void stopPicking() {
  if (!L.picking) return;
  L.picking = L.dragging = false;
  XUngrabPointer(L.d, CurrentTime);
  XUngrabKeyboard(L.d, CurrentTime);
  for (Window& b : L.band)
    if (b) XDestroyWindow(L.d, b), b = 0;
  L.cb.hud("", 0, 0);
  XSync(L.d, False);
}
void picked(int x, int y) {
  const Rect r{std::min(x, L.px), std::min(y, L.py), std::abs(x - L.px), std::abs(y - L.py)};
  stopPicking();
  Program p;
  const int mx = r.x + r.w / 2, my = r.y + r.h / 2;
  if (!findProgram(p, &mx, &my)) return;
  if (r.w >= 32 && r.h >= 32) {
    int b[4];
    saveBox(classOf(p.client), intersect(r, p.rect), p.rect);
    if (loadBox(classOf(p.client), b)) start(p, 0, b);
  } else {
    settingSet("boxes", classOf(p.client).c_str(), "");  // a click asks for the viewer itself, not the box drawn earlier
    start(p, viewerIn(p, &mx, &my), nullptr);
  }
}

void pump() {
  while (XPending(L.d)) {
    XEvent e;
    XNextEvent(L.d, &e);
    if (e.type == L.damageEvent + XDamageNotify) {
      if (L.damage) XDamageSubtract(L.d, L.damage, None, None);
      L.dirty = true;
    } else if (e.type == Expose && e.xexpose.window == L.overlay) {
      L.dirty = true;
    } else if (L.picking && e.type == ButtonPress) {
      if (e.xbutton.button != 1) stopPicking();
      else L.dragging = true, L.px = e.xbutton.x_root, L.py = e.xbutton.y_root;
    } else if (L.picking && e.type == MotionNotify && L.dragging) {
      showBand({std::min(e.xmotion.x_root, L.px), std::min(e.xmotion.y_root, L.py), std::abs(e.xmotion.x_root - L.px), std::abs(e.xmotion.y_root - L.py)});
    } else if (L.picking && e.type == ButtonRelease && L.dragging) {
      picked(e.xbutton.x_root, e.xbutton.y_root);
    } else if (e.type == KeyPress) {
      const KeySym k = XLookupKeysym(&e.xkey, 0);
      if (L.picking) {
        if (k == XK_Escape) stopPicking();
      } else if (k == XK_h) {
        if (L.on) lensOff();
        else L.cb.toggleKey();
      } else if (L.on) {
        for (auto& key : kKeys)
          if (key.first == k) lensAdjust(key.second);
      }
    }
  }
  XFlush(L.d);
}
gboolean onReadable(gint, GIOCondition, gpointer) { return pump(), G_SOURCE_CONTINUE; }

std::string settingsFile() {
  const std::string dir = std::string(g_get_user_config_dir()) + "/fabiocolor";
  g_mkdir_with_parents(dir.c_str(), 0700);
  return dir + "/high-frequency-view.ini";
}

}  // namespace

namespace hfview {

std::string settingGet(const char* group, const char* key, const std::string& def) {
  GKeyFile* f = g_key_file_new();
  g_key_file_load_from_file(f, settingsFile().c_str(), G_KEY_FILE_NONE, nullptr);
  char* v = g_key_file_get_string(f, group, key, nullptr);
  const std::string out = v ? v : def;
  g_free(v);
  g_key_file_free(f);
  return out;
}
void settingSet(const char* group, const char* key, const std::string& value) {
  GKeyFile* f = g_key_file_new();
  g_key_file_load_from_file(f, settingsFile().c_str(), G_KEY_FILE_NONE, nullptr);
  if (value.empty()) g_key_file_remove_key(f, group, key, nullptr);
  else g_key_file_set_string(f, group, key, value.c_str());
  g_key_file_save_to_file(f, settingsFile().c_str(), nullptr);
  g_key_file_free(f);
}

bool lensInit(const LensCallbacks& cb, std::string& error) {
  L.cb = cb;
  XSetErrorHandler(onError);
  L.d = XOpenDisplay(nullptr);
  if (!L.d) return error = "No X display. On Wayland, XWayland must be available.", false;
  L.root = DefaultRootWindow(L.d);
  const char* w = std::getenv("WAYLAND_DISPLAY");
  L.wayland = w && *w;
  int event = 0, err = 0, major = 0, minor = 2;
  if (!XCompositeQueryExtension(L.d, &event, &err) || !XCompositeQueryVersion(L.d, &major, &minor) || (!major && minor < 2) ||
      !XDamageQueryExtension(L.d, &L.damageEvent, &err) || !XShapeQueryExtension(L.d, &event, &err) || !XShmQueryExtension(L.d))
    return error = "This X display lacks the Composite, Damage, Shape or shared memory extension.", false;
  if (!eglStart(error)) return false;
  L.sigma = std::clamp(g_ascii_strtod(settingGet("lens", "sigma", "6").c_str(), nullptr), 0.5, 50.0);
  L.gain = std::clamp(g_ascii_strtod(settingGet("lens", "gain", "4").c_str(), nullptr), 0.0, 20.0);
  L.hotkeyOk = grabKey(XK_h, true);
  g_unix_fd_add(ConnectionNumber(L.d), G_IO_IN, onReadable, nullptr);
  pump();
  return true;
}
bool lensHotkeyOk() { return L.hotkeyOk; }
bool lensIsOn() { return L.on; }
double lensSigma() { return L.sigma; }
double lensGain() { return L.gain; }

void lensOff() {
  if (!L.on) return;
  L.on = L.visible = false;
  if (L.timer) g_source_remove(L.timer), L.timer = 0;
  for (auto& k : kKeys) grabKey(k.first, false);
  if (L.damage) XDamageDestroy(L.d, L.damage), L.damage = 0;
  if (L.pixmap) XFreePixmap(L.d, L.pixmap), L.pixmap = 0;
  freeImage();
  XCompositeUnredirectWindow(L.d, L.frame, CompositeRedirectAutomatic);
  eglMakeCurrent(L.egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (L.surface != EGL_NO_SURFACE) eglDestroySurface(L.egl, L.surface), L.surface = EGL_NO_SURFACE;
  if (L.overlay) XDestroyWindow(L.d, L.overlay), L.overlay = 0;
  L.holes.clear();
  XSync(L.d, False);
  L.cb.hud("", 0, 0);
  L.cb.changed();
}

void lensToggleAtPointer() {
  if (L.on) return lensOff();
  Window r = 0, c = 0;
  int x = 0, y = 0, wx = 0, wy = 0;
  unsigned m = 0;
  XQueryPointer(L.d, L.root, &r, &c, &x, &y, &wx, &wy, &m);
  Program p;
  if (findProgram(p, &x, &y)) startOn(p, &x, &y);
  else lensToggleFromButton();
  pump();
}
void lensToggleFromButton() {
  if (L.on) return lensOff();
  Program p;
  if (findProgram(p, nullptr, nullptr)) startOn(p, nullptr, nullptr);
  else L.cb.message(L.wayland ? "No program window found. On Wayland the view works over programs that run through XWayland, such as Resolve, Nuke and Natron."
                              : "No program window found.");
  pump();
}

void lensPick() {
  lensOff();
  stopPicking();
  const Cursor cross = XCreateFontCursor(L.d, XC_crosshair);
  const int ok = XGrabPointer(L.d, L.root, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, cross, CurrentTime);
  XFreeCursor(L.d, cross);
  if (ok != GrabSuccess) return L.cb.message("Another program holds the mouse. Close its menus and try again.");
  XGrabKeyboard(L.d, L.root, False, GrabModeAsync, GrabModeAsync, CurrentTime);
  L.picking = true;
  L.cb.hud("Click a viewer, or drag a box round the picture (remembered). Esc cancels.", DisplayWidth(L.d, DefaultScreen(L.d)) / 2, 60);
  pump();
}
bool lensHasBox() {
  int b[4];
  return !L.lastClass.empty() && loadBox(L.lastClass, b);
}
void lensForgetBox() {
  settingSet("boxes", L.lastClass.c_str(), "");
  lensOff();
}

void lensAdjust(Key k) {
  switch (k) {
    case SigmaDown: L.sigma = std::max(0.5, L.sigma / 1.25); break;
    case SigmaUp: L.sigma = std::min(50.0, L.sigma * 1.25); break;
    case GainDown: L.gain = std::max(0.0, L.gain - 1); break;
    case GainUp: L.gain = std::min(20.0, L.gain + 1); break;
    case Defaults: L.sigma = kSigmaDefault, L.gain = kGainDefault; break;
  }
  char buf[G_ASCII_DTOSTR_BUF_SIZE];
  settingSet("lens", "sigma", g_ascii_formatd(buf, sizeof(buf), "%.4g", L.sigma));
  settingSet("lens", "gain", g_ascii_formatd(buf, sizeof(buf), "%.4g", L.gain));
  if (!L.on) return;
  L.dirty = true;
  hud();
}

int lensSelfTest(int argc, char** argv) {
  if (argc != 8) return 2;
  const int w = std::atoi(argv[3]), h = std::atoi(argv[4]);
  const double sigma = g_ascii_strtod(argv[5], nullptr), gain = g_ascii_strtod(argv[6], nullptr);
  if (w <= 0 || h <= 0) return 2;
  std::vector<float> rgb(size_t(w) * h * 3), rgba(size_t(w) * h * 4);
  std::ifstream in(argv[2], std::ios::binary);
  if (!in.read(reinterpret_cast<char*>(rgb.data()), std::streamsize(rgb.size() * 4))) return 1;
  EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, nullptr, nullptr);  // no window, no screen
  if (d == EGL_NO_DISPLAY || !eglInitialize(d, nullptr, nullptr)) {
    auto devices = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(eglGetProcAddress("eglQueryDevicesEXT"));
    EGLDeviceEXT dev[8];
    EGLint n = 0;
    if (!devices || !devices(8, dev, &n) || !n) return std::fprintf(stderr, "no EGL device\n"), 1;
    d = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, dev[0], nullptr);
    if (!eglInitialize(d, nullptr, nullptr)) return std::fprintf(stderr, "EGL\n"), 1;
  }
  eglBindAPI(EGL_OPENGL_API);
  const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_NONE};
  EGLContext c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attr);
  if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) return std::fprintf(stderr, "no OpenGL 3.3\n"), 1;
  Filter f;
  std::string error;
  if (!f.init(error)) return std::fprintf(stderr, "%s\n", error.c_str()), 1;
  GLuint t[2], fbo;
  glGenTextures(2, t);
  for (int i = 1; i >= 0; --i) {
    glBindTexture(GL_TEXTURE_2D, t[i]);
    glTexImage2D(GL_TEXTURE_2D, 0, i ? GL_RGBA32F : GL_RGB32F, w, h, 0, GL_RGB, GL_FLOAT, i ? nullptr : rgb.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  }
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
  f.draw(t[0], w, h, sigma, gain, fbo, false);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, rgba.data());
  if (glGetError() != GL_NO_ERROR) return std::fprintf(stderr, "OpenGL error\n"), 1;
  for (size_t p = 0; p < size_t(w) * h; ++p)
    for (int k = 0; k < 3; ++k) rgb[p * 3 + k] = rgba[p * 4 + k];
  std::ofstream(argv[7], std::ios::binary).write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size() * 4));
  return 0;
}

}  // namespace hfview
