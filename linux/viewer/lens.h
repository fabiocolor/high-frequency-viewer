#pragma once
#include <functional>
#include <string>

namespace hfview {

// The overlay: finds the viewer in another program's window, captures that window, draws the view.
struct LensCallbacks {
  std::function<void()> changed;                       // on or off
  std::function<void(const std::string&, int x, int y)> hud;  // text to show briefly; empty hides it
  std::function<void(const std::string&)> message;     // something the user should read
  std::function<void()> toggleKey;                     // Ctrl+Alt+Shift+H, with the lens off
};
enum Key { SigmaDown = 1, SigmaUp, GainDown, GainUp, Defaults };

bool lensInit(const LensCallbacks& cb, std::string& error);
bool lensHotkeyOk();
bool lensIsOn();
void lensOff();
void lensToggleAtPointer();
void lensToggleFromButton();
void lensPick();                 // click a viewer or drag a box round the picture
bool lensHasBox();               // a box is remembered for the last program
void lensForgetBox();
void lensAdjust(Key k);
double lensSigma();
double lensGain();

int lensSelfTest(int argc, char** argv);  // --lens-selftest <in.f32> <w> <h> <sigma> <gain> <out.f32>

// Settings: ~/.config/fabiocolor/high-frequency-view.ini
std::string settingGet(const char* group, const char* key, const std::string& def);
void settingSet(const char* group, const char* key, const std::string& value);  // empty removes it

int runApp(int argc, char** argv);  // app.cpp: button, menu, file viewer

}  // namespace hfview
