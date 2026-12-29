// The Linux program round the lens (lens.cpp): the floating HF button, its menu, the short-lived
// labels, and the DPX/OpenEXR file viewer. GTK 3, always through X11 or XWayland.
//
//   high-frequency-view             the lens: floating button and Ctrl+Alt+Shift+H
//   high-frequency-view --toggle    switches a running lens on or off (for a desktop shortcut)
//   high-frequency-view --quit      ends a running lens
//   high-frequency-view [A] [B]     file viewer for DPX/EXR frames or sequence folders
//   high-frequency-view --viewer    the empty file viewer
#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <X11/Xatom.h>

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unistd.h>

#include "../../common/frames.h"
#include "lens.h"

using namespace hfview;

namespace {

const char kName[] = "High frequency view";

struct App {
  GtkApplication* app = nullptr;
  GtkWidget *button = nullptr, *hud = nullptr, *label = nullptr;
  bool hover = false, down = false, dragged = false;
  double downX = 0, downY = 0;
  int startX = 0, startY = 0;
  guint hudTimer = 0;
} A;

void rounded(cairo_t* c, double x, double y, double w, double h, double r) {
  cairo_new_sub_path(c);
  cairo_arc(c, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc(c, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc(c, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc(c, x + r, y + r, r, G_PI, 1.5 * G_PI);
  cairo_close_path(c);
}

void centred(cairo_t* c, const char* text, const char* font, double x, double y) {
  PangoLayout* l = pango_cairo_create_layout(c);
  PangoFontDescription* f = pango_font_description_from_string(font);
  pango_layout_set_font_description(l, f);
  pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
  pango_layout_set_text(l, text, -1);
  int w = 0, h = 0;
  pango_layout_get_pixel_size(l, &w, &h);
  cairo_move_to(c, x - w / 2.0, y - h / 2.0);
  pango_cairo_show_layout(c, l);
  pango_font_description_free(f);
  g_object_unref(l);
}

// A small window the window manager leaves alone and that never takes the focus.
GtkWidget* popup(int w, int h) {
  GtkWidget* p = gtk_window_new(GTK_WINDOW_POPUP);
  gtk_window_set_title(GTK_WINDOW(p), kName);
  gtk_window_set_default_size(GTK_WINDOW(p), w, h);
  gtk_window_set_accept_focus(GTK_WINDOW(p), FALSE);
  gtk_widget_set_app_paintable(p, TRUE);
  if (GdkVisual* v = gdk_screen_get_rgba_visual(gdk_screen_get_default())) gtk_widget_set_visual(p, v);
  gtk_widget_realize(p);
  // Marks the window as ours for the lens, which leaves it out when it looks for programs.
  const unsigned long one = 1;
  GdkWindow* g = gtk_widget_get_window(p);
  XChangeProperty(GDK_WINDOW_XDISPLAY(g), GDK_WINDOW_XID(g), gdk_x11_get_xatom_by_name("_FABIOCOLOR_HFV"), XA_CARDINAL, 32, PropModeReplace,
                  reinterpret_cast<const unsigned char*>(&one), 1);
  return p;
}
void clearBackground(cairo_t* c) {
  cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba(c, 0, 0, 0, gdk_screen_is_composited(gdk_screen_get_default()) ? 0 : 1);
  cairo_paint(c);
  cairo_set_operator(c, CAIRO_OPERATOR_OVER);
}

// ---- Labels ----
gboolean drawHud(GtkWidget* w, cairo_t* c, gpointer) {
  clearBackground(c);
  const int ww = gtk_widget_get_allocated_width(w), h = gtk_widget_get_allocated_height(w);
  rounded(c, 0, 0, ww, h, 6);
  cairo_set_source_rgba(c, 0.09, 0.09, 0.09, 0.94);
  cairo_fill(c);
  cairo_set_source_rgb(c, 0.92, 0.92, 0.92);
  centred(c, static_cast<const char*>(g_object_get_data(G_OBJECT(w), "text")), "Sans 10", ww / 2.0, h / 2.0);
  return TRUE;
}
gboolean hideHud(gpointer) {
  gtk_widget_hide(A.hud);
  return A.hudTimer = 0, G_SOURCE_REMOVE;
}
void showHud(const std::string& text, int x, int y) {
  if (A.hudTimer) g_source_remove(A.hudTimer), A.hudTimer = 0;
  if (text.empty()) return gtk_widget_hide(A.hud);
  g_object_set_data_full(G_OBJECT(A.hud), "text", g_strdup(text.c_str()), g_free);
  const int w = std::max(380, int(text.size()) * 8 + 24);
  gtk_window_resize(GTK_WINDOW(A.hud), w, 28);
  gtk_window_move(GTK_WINDOW(A.hud), x - w / 2, y);
  gtk_widget_show(A.hud);
  gtk_widget_queue_draw(A.hud);
  A.hudTimer = g_timeout_add(text.compare(0, 5, "Click") ? 1800 : 60000, hideHud, nullptr);
}
void message(const std::string& text) {
  GtkWidget* d = gtk_message_dialog_new(nullptr, GtkDialogFlags(0), GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", kName);
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text.c_str());
  g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), nullptr);
  gtk_widget_show(d);
}

// ---- Menu ----
std::string program() {
  char buf[4096]{};
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  return n > 0 ? std::string(buf, size_t(n)) : "high-frequency-view";
}
std::string autostartFile() { return std::string(g_get_user_config_dir()) + "/autostart/high-frequency-view.desktop"; }
void setAutostart(bool on) {
  if (!on) return void(unlink(autostartFile().c_str()));
  g_mkdir_with_parents((std::string(g_get_user_config_dir()) + "/autostart").c_str(), 0700);
  std::ofstream(autostartFile()) << "[Desktop Entry]\nType=Application\nName=" << kName << "\nExec=\"" << program() << "\"\nX-GNOME-Autostart-enabled=true\n";
}
void showButton(bool on) {
  settingSet("lens", "button", on ? "1" : "0");
  gtk_widget_set_visible(A.button, on);
}

void addItem(GtkWidget* m, const std::string& text, void (*f)(), bool enabled = true) {
  GtkWidget* i = gtk_menu_item_new_with_label(text.c_str());
  gtk_widget_set_sensitive(i, enabled);
  if (f) g_signal_connect(i, "activate", G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
    // After the menu has closed and let go of the mouse.
    g_timeout_add(80, [](gpointer q) -> gboolean { return reinterpret_cast<void (*)()>(q)(), G_SOURCE_REMOVE; }, p);
  }), reinterpret_cast<gpointer>(f));
  gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
}
void addCheck(GtkWidget* m, const char* text, bool on, void (*f)()) { addItem(m, std::string(on ? "\u2713 " : "    ") + text, f); }
void addLine(GtkWidget* m) { gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new()); }

void showMenu(const GdkEvent* e) {
  GtkWidget* m = gtk_menu_new();
  addItem(m, std::string(lensIsOn() ? "Turn High frequency off" : "Turn High frequency on") + (lensHotkeyOk() ? "   (Ctrl+Alt+Shift+H)" : ""), lensToggleFromButton);
  if (!lensHotkeyOk()) addItem(m, "Ctrl+Alt+Shift+H is taken by another program", nullptr, false);
  addItem(m, "Pick viewer: click it, or drag a box...", lensPick);
  if (lensHasBox()) addItem(m, "Forget the box for this program", lensForgetBox);
  addLine(m);
  char buf[80];
  std::snprintf(buf, sizeof(buf), "Sigma %.3g px   Gain %.3g", lensSigma(), lensGain());
  addItem(m, buf, nullptr, false);
  addItem(m, "Sigma +   (coarser: stains)", [] { lensAdjust(SigmaUp); });
  addItem(m, "Sigma -   (finer: grain and dust)", [] { lensAdjust(SigmaDown); });
  addItem(m, "Gain +", [] { lensAdjust(GainUp); });
  addItem(m, "Gain -", [] { lensAdjust(GainDown); });
  addItem(m, "Reset (sigma 6, gain 4)", [] { lensAdjust(Defaults); });
  addLine(m);
  addItem(m, "Open DPX/EXR file viewer...", [] {
    const std::string exe = program();
    const char* argv[] = {exe.c_str(), "--viewer", nullptr};
    g_spawn_async(nullptr, const_cast<char**>(argv), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, nullptr);
  });
  addItem(m, "Hide the HF button (start the program again to show it)", [] { showButton(false); });
  addCheck(m, "Start when signing in", access(autostartFile().c_str(), F_OK) == 0, [] { setAutostart(access(autostartFile().c_str(), F_OK) != 0); });
  addLine(m);
  addItem(m, "Quit High frequency view", [] { lensOff(), g_application_quit(G_APPLICATION(A.app)); });
  gtk_widget_show_all(m);
  g_signal_connect(m, "selection-done", G_CALLBACK(gtk_widget_destroy), nullptr);
  gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

// ---- The floating button: click on/off, drag to move, right-click for the menu ----
gboolean drawButton(GtkWidget*, cairo_t* c, gpointer) {
  clearBackground(c);
  const bool on = lensIsOn();
  auto rgb = [&](int r, int g, int b, double a = 1) { cairo_set_source_rgba(c, r / 255., g / 255., b / 255., a); };
  rounded(c, 0.5, 0.5, 67, 27, 13.5);
  const double a = on || A.hover ? 0.94 : 0.75;
  if (on) A.hover ? rgb(26, 48, 52, a) : rgb(19, 36, 40, a);
  else A.hover ? rgb(42, 46, 54, a) : rgb(26, 28, 33, a);
  cairo_fill_preserve(c);
  on ? rgb(56, 214, 174) : A.hover ? rgb(130, 140, 155) : rgb(78, 84, 94);
  cairo_set_line_width(c, 1);
  cairo_stroke(c);
  on ? rgb(56, 214, 174) : rgb(120, 128, 140);
  cairo_arc(c, 16, 14, 4, 0, 2 * G_PI);
  cairo_fill(c);
  on ? rgb(242, 252, 249) : rgb(218, 224, 232);
  centred(c, "HF", "Sans Bold 10", 42, 14);
  return TRUE;
}
gboolean onButton(GtkWidget* w, GdkEvent* e, gpointer) {
  switch (e->type) {
    case GDK_ENTER_NOTIFY: case GDK_LEAVE_NOTIFY:
      A.hover = e->type == GDK_ENTER_NOTIFY;
      gtk_widget_queue_draw(w);
      return TRUE;
    case GDK_BUTTON_PRESS:
      if (e->button.button == 3) return showMenu(e), TRUE;
      if (e->button.button != 1) return TRUE;
      A.down = true, A.dragged = false;
      A.downX = e->button.x_root, A.downY = e->button.y_root;
      gtk_window_get_position(GTK_WINDOW(w), &A.startX, &A.startY);
      return TRUE;
    case GDK_MOTION_NOTIFY: {
      if (!A.down) return TRUE;
      const double dx = e->motion.x_root - A.downX, dy = e->motion.y_root - A.downY;
      if (!A.dragged && std::hypot(dx, dy) < 5) return TRUE;
      A.dragged = true;
      gtk_window_move(GTK_WINDOW(w), A.startX + int(dx), A.startY + int(dy));
      return TRUE;
    }
    case GDK_BUTTON_RELEASE:
      if (!A.down) return TRUE;
      A.down = false;
      if (A.dragged) {
        int x = 0, y = 0;
        gtk_window_get_position(GTK_WINDOW(w), &x, &y);
        settingSet("lens", "buttonPos", std::to_string(x) + "," + std::to_string(y));
      } else {
        // Once the click has let go of the mouse (picking needs it).
        g_timeout_add(30, [](gpointer) -> gboolean { return lensToggleFromButton(), G_SOURCE_REMOVE; }, nullptr);
      }
      return TRUE;
    default: return FALSE;
  }
}
// Stays above program windows that were raised, without covering menus.
gboolean keepButtonUp(gpointer) {
  if (!gtk_widget_get_visible(A.button)) return G_SOURCE_CONTINUE;
  GdkWindow* g = gtk_widget_get_window(A.button);
  Display* d = GDK_WINDOW_XDISPLAY(g);
  Window r = 0, p = 0, *c = nullptr;
  unsigned n = 0;
  if (XQueryTree(d, DefaultRootWindow(d), &r, &p, &c, &n) && c) {
    bool above = false, raise = false;
    for (unsigned i = 0; i < n; ++i) {
      XWindowAttributes a;
      if (c[i] == GDK_WINDOW_XID(g)) above = true;
      else if (above && XGetWindowAttributes(d, c[i], &a) && a.map_state == IsViewable) {
        raise = !a.override_redirect;
        if (a.override_redirect) break;  // a menu is open
      }
    }
    if (raise) XRaiseWindow(d, GDK_WINDOW_XID(g));
  }
  if (c) XFree(c);
  return G_SOURCE_CONTINUE;
}

void activateLens(GtkApplication* app) {
  if (A.button) return showButton(true);  // started again: bring the button back
  LensCallbacks cb;
  cb.changed = [] { gtk_widget_queue_draw(A.button); };
  cb.hud = showHud;
  cb.message = message;
  cb.toggleKey = [] { lensToggleAtPointer(); };
  A.hud = popup(380, 28);
  g_signal_connect(A.hud, "draw", G_CALLBACK(drawHud), nullptr);
  cairo_region_t* none = cairo_region_create();
  gtk_widget_input_shape_combine_region(A.hud, none);
  cairo_region_destroy(none);

  A.button = popup(68, 28);
  gtk_widget_add_events(A.button, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
  g_signal_connect(A.button, "draw", G_CALLBACK(drawButton), nullptr);
  if (!gdk_screen_is_composited(gdk_screen_get_default())) {  // no transparency: cut the corners off instead
    cairo_surface_t* mask = cairo_image_surface_create(CAIRO_FORMAT_A1, 68, 28);
    cairo_t* c = cairo_create(mask);
    rounded(c, 0, 0, 68, 28, 14);
    cairo_fill(c);
    cairo_destroy(c);
    cairo_region_t* shape = gdk_cairo_region_create_from_surface(mask);
    gtk_widget_shape_combine_region(A.button, shape);
    cairo_region_destroy(shape);
    cairo_surface_destroy(mask);
  }
  g_signal_connect(A.button, "event", G_CALLBACK(onButton), nullptr);
  int x = 16, y = 76;
  std::sscanf(settingGet("lens", "buttonPos", "").c_str(), "%d,%d", &x, &y);
  GdkRectangle m;
  gdk_monitor_get_geometry(gdk_display_get_monitor_at_point(gdk_display_get_default(), x, y), &m);
  gtk_window_move(GTK_WINDOW(A.button), std::clamp(x, m.x, m.x + m.width - 68), std::clamp(y, m.y, m.y + m.height - 28));

  std::string error;
  if (!lensInit(cb, error)) {
    g_printerr("%s: %s\n", kName, error.c_str());
    GtkWidget* d = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", error.c_str());
    gtk_dialog_run(GTK_DIALOG(d));
    g_application_quit(G_APPLICATION(app));
    return;
  }
  if (settingGet("lens", "button", "1") != "0") gtk_widget_show(A.button);
  g_timeout_add(1000, keepButtonUp, nullptr);
  g_application_hold(G_APPLICATION(app));
}

// ---- File viewer ----
enum Mode { ShowA, ShowB, Split, SideBySide };
const char* const kModes[] = {"A", "B", "Split", "Side by side"};

struct View {
  GtkWidget *window = nullptr, *area = nullptr;
  Clip a, b;
  int index = 0;
  Mode mode = Split;
  double sigma = kSigmaDefault, gain = kGainDefault, divider = 0.5;
  bool original = false, full = false, dragging = false;
} V;

int count() { return int(std::max(V.a.seq.files.size(), V.b.seq.files.size())); }
std::string text(const std::wstring& w) {
  std::string s = std::filesystem::path(w).string();
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}
void refresh() {
  char buf[G_ASCII_DTOSTR_BUF_SIZE];
  settingSet("viewer", "sigma", g_ascii_formatd(buf, sizeof(buf), "%.4g", V.sigma));
  settingSet("viewer", "gain", g_ascii_formatd(buf, sizeof(buf), "%.4g", V.gain));
  settingSet("viewer", "compare", std::to_string(int(V.mode)));
  std::string t = kName;
  if (count()) {
    t = text((V.a.empty() ? V.b : V.a).seq.label());
    if (!V.a.empty() && !V.b.empty()) t += "  |  " + text(V.b.seq.label()) + "  -  " + kModes[V.mode];
    char b[160];
    std::snprintf(b, sizeof(b), "  -  frame %d/%d  -  %s  sigma %.3g  gain %.3g", V.index + 1, count(), V.original ? "Original" : "High frequency", V.sigma, V.gain);
    t += b;
  }
  gtk_window_set_title(GTK_WINDOW(V.window), t.c_str());
  gtk_widget_queue_draw(V.area);
}
void openPath(const std::string& path, bool asB) {
  Sequence seq;
  std::wstring error;
  if (!find_sequence(std::filesystem::path(path).wstring(), seq, error)) {
    GtkWidget* d = gtk_message_dialog_new(GTK_WINDOW(V.window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE, "%s", path.c_str());
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text(error).c_str());
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return;
  }
  Clip& c = asB ? V.b : V.a;
  c = Clip();
  c.seq = seq;
  if (!asB) V.index = seq.start_index;
  V.index = std::clamp(V.index, 0, std::max(0, count() - 1));
  if (asB && V.mode == ShowA) V.mode = Split;
  refresh();
}
void openDialog(bool asB) {
  GtkWidget* d = gtk_file_chooser_dialog_new(asB ? "Open B (compare)" : "Open A", GTK_WINDOW(V.window), GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel",
                                             GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, nullptr);
  GtkFileFilter* f = gtk_file_filter_new();
  gtk_file_filter_set_name(f, "DPX and OpenEXR");
  for (const char* p : {"*.dpx", "*.DPX", "*.exr", "*.EXR"}) gtk_file_filter_add_pattern(f, p);
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
  char* name = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d)) : nullptr;
  gtk_widget_destroy(d);
  if (name) openPath(name, asB), g_free(name);
}

struct Box { double x, y, w, h; };
Box fit(const Box& a, const Frame& f) {
  const double s = std::min(a.w / std::max(1, f.w), a.h / std::max(1, f.h)), w = f.w * s, h = f.h * s;
  return {a.x + (a.w - w) / 2, a.y + (a.h - h) / 2, w, h};
}
void drawFrame(cairo_t* c, Frame& f, const Box& r, const Box& clip) {
  if (!V.original) compute_view(f, V.sigma, V.gain);
  if (!f.error.empty()) {
    cairo_set_source_rgb(c, 0.8, 0.8, 0.8);
    return centred(c, f.error.c_str(), "Sans 11", clip.x + clip.w / 2, clip.y + clip.h / 2);
  }
  std::vector<uint32_t> px = to_bgra(f, !V.original);
  cairo_surface_t* s = cairo_image_surface_create_for_data(reinterpret_cast<unsigned char*>(px.data()), CAIRO_FORMAT_RGB24, f.w, f.h, f.w * 4);
  cairo_save(c);
  cairo_rectangle(c, clip.x, clip.y, clip.w, clip.h);
  cairo_clip(c);
  cairo_translate(c, r.x, r.y);
  cairo_scale(c, r.w / f.w, r.h / f.h);
  cairo_set_source_surface(c, s, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
  cairo_paint(c);
  cairo_restore(c);
  cairo_surface_destroy(s);
}
gboolean drawView(GtkWidget* w, cairo_t* c, gpointer) {
  const Box all{0, 0, double(gtk_widget_get_allocated_width(w)), double(gtk_widget_get_allocated_height(w))};
  cairo_set_source_rgb(c, 0.125, 0.125, 0.125);
  cairo_paint(c);
  if (!count()) {
    cairo_set_source_rgb(c, 0.86, 0.86, 0.86);
    centred(c, "Drop a DPX or EXR frame or a sequence folder here, or press O.\nShift + drop (or Shift+O) opens a second one to compare.\n\n"
               "H view on/off   C compare mode   [ ] sigma   - + gain   0 defaults   F11 full screen", "Sans 11", all.w / 2, all.h / 2);
    return TRUE;
  }
  const Mode mode = V.a.empty() || V.b.empty() ? ShowA : V.mode;
  auto fa = (V.a.empty() ? V.b : V.a).frame(V.index), fb = V.b.frame(V.index);
  if (mode == SideBySide) {
    const Box l{0, 0, all.w / 2 - 2, all.h}, r{all.w / 2 + 2, 0, all.w / 2 - 2, all.h};
    drawFrame(c, *fa, fit(l, *fa), l);
    drawFrame(c, *fb, fit(r, *fb), r);
  } else if (mode == Split) {
    const Box r = fit(all, fa->error.empty() ? *fa : *fb);
    const double x = std::round(r.x + r.w * V.divider);
    drawFrame(c, *fa, r, {0, 0, x, all.h});
    drawFrame(c, *fb, r, {x, 0, all.w - x, all.h});
    cairo_set_source_rgb(c, 1, 0.67, 0);
    cairo_rectangle(c, x, r.y, 1, r.h);
    cairo_fill(c);
  } else {
    Frame& f = mode == ShowB ? *fb : *fa;
    drawFrame(c, f, fit(all, f), all);
  }
  return TRUE;
}
void step(int n) {
  if (!count()) return;
  V.index = std::clamp(V.index + n, 0, count() - 1);
  refresh();
}
gboolean onKey(GtkWidget*, GdkEventKey* e, gpointer) {
  if (e->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK)) return FALSE;
  const bool shift = e->state & GDK_SHIFT_MASK;
  switch (gdk_keyval_to_lower(e->keyval)) {
    case GDK_KEY_Left: step(shift ? -10 : -1); return TRUE;
    case GDK_KEY_Right: step(shift ? 10 : 1); return TRUE;
    case GDK_KEY_Home: step(-count()); return TRUE;
    case GDK_KEY_End: step(count()); return TRUE;
    case GDK_KEY_o: openDialog(shift); return TRUE;
    case GDK_KEY_F11: case GDK_KEY_f:
      V.full = !V.full;
      V.full ? gtk_window_fullscreen(GTK_WINDOW(V.window)) : gtk_window_unfullscreen(GTK_WINDOW(V.window));
      return TRUE;
    case GDK_KEY_Escape:
      if (V.full) V.full = false, gtk_window_unfullscreen(GTK_WINDOW(V.window));
      return TRUE;
    case GDK_KEY_h: V.original = !V.original; break;
    case GDK_KEY_c: V.mode = Mode((V.mode + 1) % 4); break;
    case GDK_KEY_bracketleft: V.sigma = clampSigma(V.sigma / 1.25); break;
    case GDK_KEY_bracketright: V.sigma = clampSigma(V.sigma * 1.25); break;
    case GDK_KEY_minus: case GDK_KEY_KP_Subtract: V.gain = clampGain(V.gain - 1); break;
    case GDK_KEY_equal: case GDK_KEY_plus: case GDK_KEY_KP_Add: V.gain = clampGain(V.gain + 1); break;
    case GDK_KEY_0: V.sigma = kSigmaDefault, V.gain = kGainDefault; break;
    default: return FALSE;
  }
  refresh();
  return TRUE;
}
gboolean onViewMouse(GtkWidget* w, GdkEvent* e, gpointer) {
  if (e->type == GDK_SCROLL) {
    if (e->scroll.direction == GDK_SCROLL_UP) step(-1);
    if (e->scroll.direction == GDK_SCROLL_DOWN) step(1);
    return TRUE;
  }
  if (e->type == GDK_BUTTON_RELEASE) V.dragging = false;
  if (e->type == GDK_BUTTON_PRESS && e->button.button == 1 && V.mode == Split && !V.a.empty() && !V.b.empty()) V.dragging = true;
  double x = 0, y = 0;
  if (!V.dragging || !gdk_event_get_coords(e, &x, &y)) return FALSE;
  const Box r = fit({0, 0, double(gtk_widget_get_allocated_width(w)), double(gtk_widget_get_allocated_height(w))}, *V.a.frame(V.index));
  V.divider = std::clamp((x - r.x) / std::max(1., r.w), 0., 1.);
  gtk_widget_queue_draw(w);
  return TRUE;
}
void onDrop(GtkWidget*, GdkDragContext*, gint, gint, GtkSelectionData* data, guint, guint, gpointer) {
  char** uris = gtk_selection_data_get_uris(data);
  GdkModifierType mods{};
  gdk_device_get_state(gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_display_get_default())), gtk_widget_get_window(V.window), nullptr, &mods);
  for (int i = 0; uris && uris[i] && i < 2; ++i)
    if (char* p = g_filename_from_uri(uris[i], nullptr, nullptr)) openPath(p, (mods & GDK_SHIFT_MASK) || i == 1), g_free(p);
  g_strfreev(uris);
}
int runViewer(int argc, char** argv) {
  gtk_init(&argc, &argv);
  V.sigma = clampSigma(g_ascii_strtod(settingGet("viewer", "sigma", "6").c_str(), nullptr));
  V.gain = clampGain(g_ascii_strtod(settingGet("viewer", "gain", "4").c_str(), nullptr));
  V.mode = Mode(std::clamp(std::atoi(settingGet("viewer", "compare", "2").c_str()), 0, 3));
  V.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(V.window), 1280, 800);
  gtk_window_set_icon_name(GTK_WINDOW(V.window), "high-frequency-view");
  V.area = gtk_drawing_area_new();
  gtk_container_add(GTK_CONTAINER(V.window), V.area);
  gtk_widget_add_events(V.area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK);
  gtk_drag_dest_set(V.area, GTK_DEST_DEFAULT_ALL, nullptr, 0, GDK_ACTION_COPY);
  gtk_drag_dest_add_uri_targets(V.area);
  g_signal_connect(V.area, "drag-data-received", G_CALLBACK(onDrop), nullptr);
  g_signal_connect(V.area, "draw", G_CALLBACK(drawView), nullptr);
  g_signal_connect(V.area, "event", G_CALLBACK(onViewMouse), nullptr);
  g_signal_connect(V.window, "key-press-event", G_CALLBACK(onKey), nullptr);
  g_signal_connect(V.window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
  gtk_widget_show_all(V.window);
  refresh();
  bool second = false;
  for (int i = 1; i < argc; ++i)
    if (argv[i][0] != '-') openPath(argv[i], second), second = true;
  gtk_main();
  return 0;
}

int onCommandLine(GApplication* app, GApplicationCommandLine* line, gpointer) {
  int n = 0;
  char** args = g_application_command_line_get_arguments(line, &n);
  const std::string arg = n > 1 ? args[1] : "";
  g_strfreev(args);
  const bool running = A.button != nullptr;
  if (arg == "--quit") {
    if (running) lensOff();
    g_application_quit(app);
  } else if (arg == "--toggle" && running) {
    lensToggleFromButton();
  } else {
    activateLens(GTK_APPLICATION(app));
    if (arg == "--toggle") lensToggleFromButton();
  }
  return 0;
}

}  // namespace

namespace hfview {
int runApp(int argc, char** argv) {
  gdk_set_allowed_backends("x11");  // Wayland lets no program place a window over another one
  const std::string arg = argc > 1 ? argv[1] : "";
  if (arg == "--viewer" || (!arg.empty() && arg[0] != '-')) return runViewer(argc, argv);
  A.app = gtk_application_new("com.fabiocolor.HighFrequencyView", G_APPLICATION_HANDLES_COMMAND_LINE);
  g_signal_connect(A.app, "command-line", G_CALLBACK(onCommandLine), nullptr);
  return g_application_run(G_APPLICATION(A.app), argc, argv);
}
}  // namespace hfview

int main(int argc, char** argv) {
  std::setlocale(LC_ALL, "");
  if (argc > 1 && !std::strcmp(argv[1], "--lens-selftest")) return lensSelfTest(argc, argv);
  return runApp(argc, argv);
}
