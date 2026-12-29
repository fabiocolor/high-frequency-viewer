// High frequency lens for macOS: the High frequency view (spec v1) over another program's own
// viewer, display only. The macOS counterpart of windows/viewer/lens.cpp.
//
// Lives in the menu bar. Command+Option+Shift+H, or the floating HF button, puts the view over
// the viewer. ScreenCaptureKit delivers the pictures of that one program window, Metal filters
// them, and a window that takes no mouse, pen or keyboard input shows the result exactly over the viewer.
// Nothing is read from or written to the program, its project or its renders, and no code runs
// inside it. Because only the program's own window is captured, the view never filters itself and
// windows in front of the viewer are never part of the picture; the view is left open where they are.
//
// Finding the viewer: Accessibility names it when the user has allowed that. Otherwise the user
// drags a box round it once per program; the box is remembered relative to the window's edges.
//
// The picture is what the program shows: 8-bit, after its zoom and display transform. Sigma is
// in screen pixels (physical ones on a Retina display).
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <CoreMedia/CoreMedia.h>
#import <QuartzCore/CAMetalLayer.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <ServiceManagement/ServiceManagement.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>

#import "filter.h"
#import "lens.h"

using hfview::Hole;

static const double kSigmaDefault = 6, kGainDefault = 4, kMaxScreenSigma = 100;
static const NSWindowLevel kOverlayLevel = NSFloatingWindowLevel;  // above program windows, below their menus
static const NSWindowLevel kButtonLevel = NSStatusWindowLevel;
static NSString* const kAreas = @"areas";
static NSString* const kNoPermission =
    @"High frequency view needs Screen Recording permission to see the viewer.\n\nAllow it in System Settings > Privacy & "
    @"Security > Screen & System Audio Recording, then open High frequency view again. Pictures stay on this Mac.";

// ---- Geometry: Quartz (origin at the top left of the main display, y down) and Cocoa ----
static CGFloat mainHeight() { return NSScreen.screens.firstObject.frame.size.height; }
static NSRect toCocoa(CGRect r) { return NSMakeRect(r.origin.x, mainHeight() - r.origin.y - r.size.height, r.size.width, r.size.height); }
static CGPoint mouseQuartz() {
  const NSPoint p = NSEvent.mouseLocation;
  return CGPointMake(p.x, mainHeight() - p.y);
}
static NSScreen* screenOf(CGRect quartz) {
  const NSRect r = toCocoa(quartz);
  NSScreen* best = NSScreen.mainScreen;
  CGFloat area = 0;
  for (NSScreen* s in NSScreen.screens) {
    const NSRect i = NSIntersectionRect(s.frame, r);
    if (i.size.width * i.size.height > area) area = i.size.width * i.size.height, best = s;
  }
  return best;
}

struct WindowInfo {
  CGWindowID id = 0;
  pid_t pid = 0;
  int layer = 0;
  double alpha = 1;
  CGRect bounds{};
};

// The windows on screen, front to back.
static std::vector<WindowInfo> windowsOnScreen() {
  std::vector<WindowInfo> out;
  NSArray* list = CFBridgingRelease(
      CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
  for (NSDictionary* d in list) {
    WindowInfo w;
    w.id = [d[(id)kCGWindowNumber] unsignedIntValue];
    w.pid = [d[(id)kCGWindowOwnerPID] intValue];
    w.layer = [d[(id)kCGWindowLayer] intValue];
    w.alpha = [d[(id)kCGWindowAlpha] doubleValue];
    if (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)d[(id)kCGWindowBounds], &w.bounds)) continue;
    out.push_back(w);
  }
  return out;
}

static bool isProgramWindow(const WindowInfo& w) {
  return w.pid != getpid() && w.layer >= 0 && w.layer <= kOverlayLevel && w.alpha > 0.05 && w.bounds.size.width >= 300 &&
         w.bounds.size.height >= 200;
}

static NSString* appKey(pid_t pid) {
  NSRunningApplication* a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
  return a.bundleIdentifier ?: a.localizedName ?: @"unknown";
}
static NSString* appName(pid_t pid) {
  return [NSRunningApplication runningApplicationWithProcessIdentifier:pid].localizedName ?: @"this program";
}

// ---- Accessibility (only when the user has allowed it). Calls wait for the other program, so
// they run on their own queue with a short timeout, never on the main thread. ----
static bool axRect(AXUIElementRef e, CGRect& r) {
  CFTypeRef p = nullptr, s = nullptr;
  bool ok = AXUIElementCopyAttributeValue(e, kAXPositionAttribute, &p) == kAXErrorSuccess &&
            AXUIElementCopyAttributeValue(e, kAXSizeAttribute, &s) == kAXErrorSuccess &&
            AXValueGetValue((AXValueRef)p, kAXValueTypeCGPoint, &r.origin) && AXValueGetValue((AXValueRef)s, kAXValueTypeCGSize, &r.size);
  if (p) CFRelease(p);
  if (s) CFRelease(s);
  return ok;
}

static id axViewerAt(pid_t pid, CGPoint at, CGRect window, CGRect& rect) {
  id app = CFBridgingRelease(AXUIElementCreateApplication(pid));
  AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)app, 0.5);
  AXUIElementRef hit = nullptr;
  if (AXUIElementCopyElementAtPosition((__bridge AXUIElementRef)app, float(at.x), float(at.y), &hit) != kAXErrorSuccess || !hit)
    return nil;
  id e = CFBridgingRelease(hit);
  AXUIElementSetMessagingTimeout(hit, 0.5);
  if (!axRect(hit, rect) || rect.size.width < 200 || rect.size.height < 150 || !CGRectContainsRect(CGRectInset(window, -2, -2), rect))
    return nil;
  if (rect.size.width >= window.size.width - 1 && rect.size.height >= window.size.height - 40) return nil;  // the window itself
  return e;
}

// ---- Windows that never take the focus ----
@interface HFPanel : NSPanel
@property BOOL wantsKeys;
@end
@implementation HFPanel
- (BOOL)canBecomeKeyWindow { return self.wantsKeys; }
- (BOOL)canBecomeMainWindow { return NO; }
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen*)s { return r; }
@end

static HFPanel* makePanel(NSRect frame, NSWindowLevel level, bool passThrough) {
  HFPanel* p = [[HFPanel alloc] initWithContentRect:frame
                                          styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
  p.level = level;
  p.opaque = NO;
  p.backgroundColor = NSColor.clearColor;
  p.hasShadow = NO;
  p.hidesOnDeactivate = NO;
  p.releasedWhenClosed = NO;
  p.ignoresMouseEvents = passThrough;
  p.animationBehavior = NSWindowAnimationBehaviorNone;
  p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                         NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
  return p;
}

static void drawLabel(NSRect r, NSString* text) {
  [[NSColor colorWithWhite:0.09 alpha:0.94] setFill];
  [[NSBezierPath bezierPathWithRoundedRect:r xRadius:6 yRadius:6] fill];
  NSDictionary* a = @{NSFontAttributeName : [NSFont systemFontOfSize:12], NSForegroundColorAttributeName : [NSColor colorWithWhite:0.92 alpha:1]};
  const NSSize s = [text sizeWithAttributes:a];
  [text drawAtPoint:NSMakePoint(NSMidX(r) - s.width / 2, NSMidY(r) - s.height / 2) withAttributes:a];
}

@interface HFLabel : NSView
@property(copy, nonatomic) NSString* text;
@end
@implementation HFLabel
- (void)drawRect:(NSRect)r { drawLabel(self.bounds, self.text ?: @""); }
@end

@class HFLens;

@interface HFButton : NSView
@property(weak) HFLens* lens;
@property BOOL on, hover, down, dragged;
@property NSPoint downAt, startOrigin;
@end

@interface HFPicker : NSView
@property(weak) HFLens* lens;
@property NSPoint from, to;
@property BOOL dragging;
@property(copy) NSString* hint;
@end

// What is being drawn now. Written on the main thread, read on the render queue.
struct Shot {
  double sigma = kSigmaDefault, gain = kGainDefault;
  int ox = 0, oy = 0, w = 0, h = 0;    // the region in the captured window's pixels
  int fullW = 0, fullH = 0;            // the captured window in pixels
  bool visible = true;
  std::vector<Hole> holes;
};

@interface HFLens : NSObject <NSApplicationDelegate, SCStreamOutput, SCStreamDelegate, NSMenuDelegate>
- (void)toggleAtPointer;
- (void)toggleFromButton;
- (void)pickedPoint:(CGPoint)p;
- (void)pickedBox:(CGRect)r;
- (void)stopPicker;
- (NSMenu*)menu;
- (void)saveButton;
- (void)adjust:(int)key;
@end

enum { KeyToggle = 1, KeySigmaDown, KeySigmaUp, KeyGainDown, KeyGainUp, KeyDefaults };

static OSStatus onHotKey(EventHandlerCallRef, EventRef event, void* self) {
  EventHotKeyID id{};
  GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id), nullptr, &id);
  HFLens* lens = (__bridge HFLens*)self;
  if (id.id == KeyToggle) [lens toggleAtPointer];
  else [lens adjust:int(id.id)];
  return noErr;
}

@implementation HFLens {
  NSStatusItem* _status;
  HFPanel *_overlay, *_hud, *_buttonPanel;
  HFButton* _button;
  NSMutableArray<HFPanel*>* _pickers;
  CAMetalLayer* _layer;
  NSTimer* _timer;
  EventHotKeyRef _keys[8];
  BOOL _toggleKeyOk;
  double _sigma, _gain;
  CFTimeInterval _hudUntil;

  BOOL _on;
  unsigned _generation;  // one per start: late answers about an earlier one are dropped
  pid_t _pid;
  CGWindowID _window;
  CGRect _windowRect, _region;  // points, Quartz
  double _scale;
  NSArray<NSNumber*>* _insets;  // the box the user drew: distances from the window's edges (l, t, r, b)
  id _element;                  // the viewer as Accessibility names it
  BOOL _elementBusy;
  CGRect _elementRect;          // relative to the window's top left
  pid_t _lastPid;

  SCStream* _stream;
  dispatch_queue_t _render, _ax;
  hfview::Filter _filter;
  std::mutex _m;
  Shot _shot;                  // guarded by _m
  CMSampleBufferRef _last;     // render queue only
  unsigned _renderGeneration;  // render queue only
}

// ---- Start-up ----
- (void)applicationDidFinishLaunching:(NSNotification*)n {
  _render = dispatch_queue_create("com.fabiocolor.hfv.render", DISPATCH_QUEUE_SERIAL);
  _ax = dispatch_queue_create("com.fabiocolor.hfv.ax", DISPATCH_QUEUE_SERIAL);
  _pickers = [NSMutableArray array];
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  [d registerDefaults:@{@"sigma" : @(kSigmaDefault), @"gain" : @(kGainDefault), @"button" : @YES}];
  _sigma = std::clamp([d doubleForKey:@"sigma"], 0.5, 50.0);
  _gain = std::clamp([d doubleForKey:@"gain"], 0.0, 20.0);

  std::string error;
  if (!_filter.init(MTLCreateSystemDefaultDevice(), MTLPixelFormatBGRA8Unorm, error)) {
    [self alert:[NSString stringWithFormat:@"The graphics filter could not start: %s", error.c_str()]];
    [NSApp terminate:nil];
    return;
  }
  EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed};
  InstallApplicationEventHandler(&onHotKey, 1, &type, (__bridge void*)self, nullptr);
  _toggleKeyOk = [self hotKey:KeyToggle code:kVK_ANSI_H];

  _status = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
  _status.button.title = @"HF";
  _status.button.toolTip = @"High frequency view (Command+Option+Shift+H over any viewer)";
  NSMenu* m = [NSMenu new];
  m.delegate = self;
  _status.menu = m;

  [self makeButton];
  if (!CGPreflightScreenCaptureAccess()) CGRequestScreenCaptureAccess();  // macOS asks the user, once
}

- (void)applicationWillTerminate:(NSNotification*)n { [self off]; }
- (BOOL)applicationShouldHandleReopen:(NSApplication*)a hasVisibleWindows:(BOOL)v {
  [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"button"];
  [_buttonPanel orderFrontRegardless];
  return NO;
}

- (BOOL)hotKey:(int)key code:(UInt32)code {
  return RegisterEventHotKey(code, cmdKey | optionKey | shiftKey, EventHotKeyID{'HFvw', UInt32(key)}, GetApplicationEventTarget(), 0,
                             &_keys[key]) == noErr;
}

- (void)alert:(NSString*)text {
  NSAlert* a = [NSAlert new];
  a.messageText = @"High frequency view";
  a.informativeText = text;
  [NSApp activateIgnoringOtherApps:YES];
  [a runModal];
}

// ---- The floating button ----
- (void)makeButton {
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  const NSRect v = NSScreen.screens.firstObject.visibleFrame;
  NSRect r = NSMakeRect(v.origin.x + 16, NSMaxY(v) - 76 - 28, 68, 28);
  if ([d objectForKey:@"buttonX"]) {
    const NSRect saved = NSMakeRect([d doubleForKey:@"buttonX"], [d doubleForKey:@"buttonY"], 68, 28);
    for (NSScreen* s in NSScreen.screens)
      if (NSContainsRect(s.frame, saved)) r = saved;  // still on a screen
  }
  _buttonPanel = makePanel(r, kButtonLevel, false);
  _button = [[HFButton alloc] initWithFrame:NSMakeRect(0, 0, 68, 28)];
  _button.lens = self;
  _buttonPanel.contentView = _button;
  if ([d boolForKey:@"button"]) [_buttonPanel orderFrontRegardless];
}
- (void)saveButton {
  [NSUserDefaults.standardUserDefaults setDouble:_buttonPanel.frame.origin.x forKey:@"buttonX"];
  [NSUserDefaults.standardUserDefaults setDouble:_buttonPanel.frame.origin.y forKey:@"buttonY"];
}
- (void)toggleButton:(id)s {
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  const BOOL show = ![d boolForKey:@"button"];
  [d setBool:show forKey:@"button"];
  if (show) [_buttonPanel orderFrontRegardless];
  else [_buttonPanel orderOut:nil];
}

// ---- Menu ----
- (NSMenu*)menu {
  NSMenu* m = [NSMenu new];
  [self menuNeedsUpdate:m];
  return m;
}
- (void)menuNeedsUpdate:(NSMenu*)m {
  [m removeAllItems];
  auto add = [&](NSString* title, SEL action, NSInteger tag = 0) {
    NSMenuItem* i = [m addItemWithTitle:title action:action keyEquivalent:@""];
    i.target = self;
    i.tag = tag;
    return i;
  };
  NSMenuItem* t = add(_on ? @"Turn High frequency off" : @"Turn High frequency on", @selector(toggleFromButton));
  if (_toggleKeyOk) {
    t.keyEquivalent = @"h";
    t.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption | NSEventModifierFlagShift;
  } else {
    add(@"Command+Option+Shift+H is taken by another program", nil);
  }
  add(@"Pick viewer: click it, or drag a box...", @selector(startPicker));
  if (_lastPid && [NSUserDefaults.standardUserDefaults dictionaryForKey:kAreas][appKey(_lastPid)])
    add([NSString stringWithFormat:@"Forget the box for %@", appName(_lastPid)], @selector(forgetBox));
  [m addItem:NSMenuItem.separatorItem];
  add([NSString stringWithFormat:@"Sigma %.3g px   Gain %.3g", _sigma, _gain], nil);
  add(@"Sigma +   (coarser: stains)", @selector(menuAdjust:), KeySigmaUp);
  add(@"Sigma -   (finer: grain and dust)", @selector(menuAdjust:), KeySigmaDown);
  add(@"Gain +", @selector(menuAdjust:), KeyGainUp);
  add(@"Gain -", @selector(menuAdjust:), KeyGainDown);
  add(@"Reset (sigma 6, gain 4)", @selector(menuAdjust:), KeyDefaults);
  [m addItem:NSMenuItem.separatorItem];
  add(@"Open DPX/EXR file viewer...", @selector(openViewer));
  add(@"Show floating HF button", @selector(toggleButton:)).state =
      [NSUserDefaults.standardUserDefaults boolForKey:@"button"] ? NSControlStateValueOn : NSControlStateValueOff;
  if (!AXIsProcessTrusted()) add(@"Find viewers automatically (Accessibility)...", @selector(askAccessibility));
  add(@"Start when signing in", @selector(toggleLogin)).state =
      SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
  [m addItem:NSMenuItem.separatorItem];
  add(@"Quit High frequency view", @selector(quit));
}
- (void)quit { [NSApp terminate:nil]; }
- (void)menuAdjust:(NSMenuItem*)i { [self adjust:int(i.tag)]; }
- (void)askAccessibility { AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) @{(__bridge id)kAXTrustedCheckOptionPrompt : @YES}); }
- (void)toggleLogin {
  SMAppService* s = SMAppService.mainAppService;
  NSError* e = nil;
  const BOOL ok = s.status == SMAppServiceStatusEnabled ? [s unregisterAndReturnError:&e] : [s registerAndReturnError:&e];
  if (!ok) [self alert:e.localizedDescription ?: @"Could not change the sign-in item."];
}
- (void)openViewer {
  NSTask* t = [NSTask new];
  t.executableURL = NSBundle.mainBundle.executableURL;
  t.arguments = @[ @"--viewer" ];
  [t launchAndReturnError:nil];
}
// Finder opens frames here; each opens in a file viewer of its own.
- (void)application:(NSApplication*)a openURLs:(NSArray<NSURL*>*)urls {
  NSTask* t = [NSTask new];
  t.executableURL = NSBundle.mainBundle.executableURL;
  t.arguments = [@[ @"--viewer" ] arrayByAddingObjectsFromArray:[urls valueForKey:@"path"]];
  [t launchAndReturnError:nil];
}
- (void)forgetBox {
  NSMutableDictionary* a = [([NSUserDefaults.standardUserDefaults dictionaryForKey:kAreas] ?: @{}) mutableCopy];
  [a removeObjectForKey:appKey(_lastPid)];
  [NSUserDefaults.standardUserDefaults setObject:a forKey:kAreas];
  if (_on && _pid == _lastPid) [self off];
}

// ---- Choosing the viewer ----
- (void)toggleAtPointer {
  if (_on) return [self off];
  const CGPoint at = mouseQuartz();
  for (const WindowInfo& w : windowsOnScreen())
    if (isProgramWindow(w) && CGRectContainsPoint(w.bounds, at)) return [self startOn:w at:&at];
  [self toggleFromButton];
}

- (void)toggleFromButton {
  if (_on) return [self off];
  // The button never takes the focus, so the program the user works in is still in front.
  const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
  const std::vector<WindowInfo> all = windowsOnScreen();
  const WindowInfo* pick = nullptr;
  for (pid_t want : {front, _lastPid, pid_t(0)}) {
    for (const WindowInfo& w : all)
      if (!pick && isProgramWindow(w) && (!want || w.pid == want)) pick = &w;
    if (pick) break;
  }
  if (!pick) return NSBeep();
  [self startOn:*pick at:nullptr];
}

- (void)startOn:(const WindowInfo&)w at:(const CGPoint*)at {
  if (!CGPreflightScreenCaptureAccess()) {
    CGRequestScreenCaptureAccess();
    return [self alert:kNoPermission];
  }
  NSArray<NSNumber*>* box = [NSUserDefaults.standardUserDefaults dictionaryForKey:kAreas][appKey(w.pid)];
  if (box.count == 4) {
    const CGRect r = [self rectOf:box in:w.bounds];
    if (r.size.width >= 100 && r.size.height >= 80) return [self start:w region:r insets:box element:nil];
  }
  if (!AXIsProcessTrusted()) {
    _lastPid = w.pid;
    return [self startPickerWithHint:[NSString stringWithFormat:@"Drag a box round the picture in %@ (remembered). Esc cancels.", appName(w.pid)]];
  }
  // Under the pointer, or where programs keep their viewer: the upper middle of the window.
  std::vector<CGPoint> probes;
  if (at) probes.push_back(*at);
  else
    for (auto [x, y] : {std::pair{0.35, 0.30}, {0.50, 0.30}, {0.50, 0.42}, {0.28, 0.38}})
      probes.push_back(CGPointMake(w.bounds.origin.x + w.bounds.size.width * x, w.bounds.origin.y + w.bounds.size.height * y));
  const WindowInfo win = w;
  const unsigned gen = ++_generation;
  dispatch_async(_ax, ^{
    id best = nil;
    CGRect bestRect{};
    for (const CGPoint& p : probes) {
      CGRect r{};
      id e = axViewerAt(win.pid, p, win.bounds, r);
      if (e && r.size.width * r.size.height > bestRect.size.width * bestRect.size.height) best = e, bestRect = r;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      if (gen != self->_generation || self->_on) return;
      [self start:win region:best ? bestRect : win.bounds insets:nil element:best];
    });
  });
}

- (CGRect)rectOf:(NSArray<NSNumber*>*)b in:(CGRect)w {
  return CGRectMake(w.origin.x + b[0].doubleValue, w.origin.y + b[1].doubleValue,
                    w.size.width - b[0].doubleValue - b[2].doubleValue, w.size.height - b[1].doubleValue - b[3].doubleValue);
}

- (void)startPicker { [self startPickerWithHint:@"Click a viewer, or drag a box round the picture. Esc cancels."]; }
- (void)startPickerWithHint:(NSString*)hint {
  [self stopPicker];
  [self off];
  for (NSScreen* s in NSScreen.screens) {
    HFPanel* p = makePanel(s.frame, kButtonLevel + 1, false);
    p.wantsKeys = YES;
    HFPicker* v = [[HFPicker alloc] initWithFrame:NSMakeRect(0, 0, s.frame.size.width, s.frame.size.height)];
    v.lens = self;
    v.hint = hint;
    p.contentView = v;
    [p orderFrontRegardless];
    [_pickers addObject:p];
    if (NSPointInRect(NSEvent.mouseLocation, s.frame)) {
      [p makeKeyWindow];
      [p makeFirstResponder:v];
    }
  }
}
- (void)stopPicker {
  for (HFPanel* p in _pickers) [p orderOut:nil];
  [_pickers removeAllObjects];
}
- (void)setBox:(NSArray*)box for:(pid_t)pid {
  NSMutableDictionary* a = [([NSUserDefaults.standardUserDefaults dictionaryForKey:kAreas] ?: @{}) mutableCopy];
  a[appKey(pid)] = box;  // nil removes it
  [NSUserDefaults.standardUserDefaults setObject:a forKey:kAreas];
}
- (void)pickedPoint:(CGPoint)at {
  [self stopPicker];
  for (const WindowInfo& w : windowsOnScreen()) {
    if (!isProgramWindow(w) || !CGRectContainsPoint(w.bounds, at)) continue;
    [self setBox:nil for:w.pid];  // a click asks for the viewer itself, not the box drawn earlier
    if (!AXIsProcessTrusted()) return [self start:w region:w.bounds insets:nil element:nil];
    return [self startOn:w at:&at];
  }
  NSBeep();
}
- (void)pickedBox:(CGRect)r {
  [self stopPicker];
  const CGPoint mid = CGPointMake(CGRectGetMidX(r), CGRectGetMidY(r));
  for (const WindowInfo& w : windowsOnScreen()) {
    if (!isProgramWindow(w) || !CGRectContainsPoint(w.bounds, mid)) continue;
    r = CGRectIntersection(r, w.bounds);
    const CGRect b = w.bounds;
    NSArray* box = @[ @(r.origin.x - b.origin.x), @(r.origin.y - b.origin.y), @(CGRectGetMaxX(b) - CGRectGetMaxX(r)), @(CGRectGetMaxY(b) - CGRectGetMaxY(r)) ];
    [self setBox:box for:w.pid];
    if (!CGPreflightScreenCaptureAccess()) return [self alert:kNoPermission];
    return [self start:w region:r insets:box element:nil];
  }
  NSBeep();
}

// ---- On and off ----
- (void)start:(WindowInfo)w region:(CGRect)region insets:(NSArray*)insets element:(id)element {
  [self off];
  _on = YES;
  const unsigned gen = ++_generation;
  _pid = _lastPid = w.pid;
  _window = w.id;
  _windowRect = w.bounds;
  _region = CGRectIntersection(region, w.bounds);
  _insets = insets;
  _element = element;
  _elementRect = CGRectOffset(region, -w.bounds.origin.x, -w.bounds.origin.y);
  _elementBusy = NO;
  _scale = screenOf(_region).backingScaleFactor;
  _button.on = YES;
  _button.needsDisplay = YES;

  _layer = [CAMetalLayer layer];
  _layer.device = _filter.device;
  _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
  _layer.colorspace = nil;  // the captured values are the display's own; they go back unchanged
  _layer.opaque = NO;
  _layer.framebufferOnly = YES;
  _layer.contentsGravity = kCAGravityTopLeft;
  _layer.actions = @{@"bounds" : NSNull.null, @"position" : NSNull.null, @"contents" : NSNull.null};
  _overlay = makePanel(toCocoa(_region), kOverlayLevel, true);
  NSView* v = _overlay.contentView;
  v.layer = _layer;
  v.wantsLayer = YES;
  {
    std::lock_guard<std::mutex> lock(_m);
    _shot = Shot();  // so the new layer gets its size even where the last one was
  }
  dispatch_async(_render, ^{ self->_renderGeneration = gen; });
  [self updateShot:{}];
  [self setVisible:YES];  // clear until the first picture arrives
  [self hotKey:KeySigmaDown code:kVK_ANSI_LeftBracket];
  [self hotKey:KeySigmaUp code:kVK_ANSI_RightBracket];
  [self hotKey:KeyGainDown code:kVK_ANSI_Minus];
  [self hotKey:KeyGainUp code:kVK_ANSI_Equal];
  [self hotKey:KeyDefaults code:kVK_ANSI_0];

  _timer = [NSTimer timerWithTimeInterval:1.0 / 30 target:self selector:@selector(track) userInfo:nil repeats:YES];
  [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
  [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                             onScreenWindowsOnly:YES
                                               completionHandler:^(SCShareableContent* c, NSError* e) {
                                                 dispatch_async(dispatch_get_main_queue(), ^{
                                                   if (gen == self->_generation && self->_on) [self capture:c error:e];
                                                 });
                                               }];
}

- (SCStreamConfiguration*)configuration {
  SCStreamConfiguration* c = [SCStreamConfiguration new];
  c.width = size_t(std::lround(_windowRect.size.width * _scale));
  c.height = size_t(std::lround(_windowRect.size.height * _scale));
  c.pixelFormat = kCVPixelFormatType_32BGRA;
  c.showsCursor = NO;
  c.scalesToFit = NO;
  c.ignoreShadowsSingleWindow = YES;
  c.captureResolution = SCCaptureResolutionBest;
  c.minimumFrameInterval = CMTimeMake(1, 60);
  c.queueDepth = 5;
  if (@available(macOS 14.2, *)) c.includeChildWindows = NO;
  return c;
}

- (void)capture:(SCShareableContent*)content error:(NSError*)e {
  SCWindow* target = nil;
  for (SCWindow* w in content.windows)
    if (w.windowID == _window) target = w;
  if (!target) {
    [self off];
    return e ? [self alert:e.localizedDescription] : NSBeep();
  }
  _stream = [[SCStream alloc] initWithFilter:[[SCContentFilter alloc] initWithDesktopIndependentWindow:target]
                               configuration:[self configuration]
                                    delegate:self];
  NSError* error = nil;
  [_stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:_render error:&error];
  const unsigned gen = _generation;
  [_stream startCaptureWithCompletionHandler:^(NSError* failed) {
    if (!failed) return;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (gen != self->_generation) return;
      [self off];
      [self alert:failed.localizedDescription];
    });
  }];
}

- (void)stream:(SCStream*)s didStopWithError:(NSError*)e {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (s == self->_stream) [self off];
  });
}

- (void)off {
  if (!_on) return;
  _on = NO;
  ++_generation;
  [_timer invalidate];
  _timer = nil;
  for (int k = KeySigmaDown; k <= KeyDefaults; ++k)
    if (_keys[k]) UnregisterEventHotKey(_keys[k]), _keys[k] = nullptr;
  [_stream stopCaptureWithCompletionHandler:nil];
  _stream = nil;
  dispatch_async(_render, ^{
    self->_renderGeneration = 0;
    if (self->_last) CFRelease(self->_last), self->_last = nullptr;
  });
  [_overlay orderOut:nil];
  _overlay = nil;
  _layer = nil;
  [_hud orderOut:nil];
  _element = nil;
  _button.on = NO;
  _button.needsDisplay = YES;
}

// ---- Following the program's window ----
- (void)track {
  if (_hudUntil && CACurrentMediaTime() > _hudUntil) _hudUntil = 0, [_hud orderOut:nil];
  const std::vector<WindowInfo> all = windowsOnScreen();
  size_t at = 0;
  while (at < all.size() && all[at].id != _window) ++at;
  if (at == all.size()) {  // minimised, hidden, on another space, or closed
    const void* wid = (const void*)uintptr_t(_window);
    CFArrayRef ids = CFArrayCreate(nullptr, &wid, 1, nullptr);
    NSArray* there = CFBridgingRelease(CGWindowListCreateDescriptionFromArray(ids));
    CFRelease(ids);
    if (!there.count) return [self off];
    return [self setVisible:NO];
  }
  const CGRect win = all[at].bounds;
  const bool resized = !CGSizeEqualToSize(win.size, _windowRect.size);
  _windowRect = win;
  CGRect r = _insets ? [self rectOf:_insets in:win]
             : _element ? CGRectOffset(_elementRect, win.origin.x, win.origin.y)
                        : win;
  r = CGRectIntersection(r, win);
  if (CGRectIsNull(r) || r.size.width < 32 || r.size.height < 32) {
    return [self setVisible:NO];
  }
  const double scale = screenOf(r).backingScaleFactor;
  if (resized || scale != _scale) {
    _scale = scale;
    [_stream updateConfiguration:[self configuration] completionHandler:nil];
  }
  if (!CGRectEqualToRect(r, _region)) {
    _region = r;
    [_overlay setFrame:toCocoa(r) display:NO];
  }
  // Leave the view open where another window is in front of the viewer. Menus and tooltips are
  // on higher levels than the overlay and show above it by themselves.
  std::vector<Hole> holes;
  for (size_t i = 0; i < at; ++i) {
    const WindowInfo& w = all[i];
    if (w.pid == getpid() || w.layer < 0 || w.layer > kOverlayLevel || w.alpha < 0.05) continue;
    const CGRect o = CGRectIntersection(w.bounds, r);
    if (CGRectIsNull(o) || o.size.width < 1 || o.size.height < 1) continue;
    holes.push_back({int(std::floor((o.origin.x - r.origin.x) * scale)), int(std::floor((o.origin.y - r.origin.y) * scale)),
                     int(std::ceil((CGRectGetMaxX(o) - r.origin.x) * scale)), int(std::ceil((CGRectGetMaxY(o) - r.origin.y) * scale))});
  }
  [self updateShot:holes];
  [self setVisible:YES];
  [self followElement];
}

- (void)setVisible:(BOOL)show {
  if (_overlay.visible == show) return;
  {
    std::lock_guard<std::mutex> lock(_m);
    _shot.visible = show;
  }
  if (!show) {
    [_overlay orderOut:nil];
    [_hud orderOut:nil];
    return;
  }
  [_overlay orderFrontRegardless];
  [self showHud];
  CAMetalLayer* layer = _layer;
  dispatch_async(_render, ^{ [self draw:layer]; });
}

// Asks the program where its viewer is now; the answer is used on a later step.
- (void)followElement {
  if (!_element || _elementBusy) return;
  _elementBusy = YES;
  id e = _element;
  const CGWindowID window = _window;
  const unsigned gen = _generation;
  dispatch_async(_ax, ^{
    CGRect r{};
    const bool ok = axRect((__bridge AXUIElementRef)e, r);
    CGRect win{};
    const void* wid = (const void*)uintptr_t(window);
    CFArrayRef ids = CFArrayCreate(nullptr, &wid, 1, nullptr);
    NSArray* d = CFBridgingRelease(CGWindowListCreateDescriptionFromArray(ids));
    CFRelease(ids);
    const bool haveWin = d.count && CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)d[0][(id)kCGWindowBounds], &win);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      if (gen != self->_generation) return;
      self->_elementBusy = NO;
      if (ok && haveWin) self->_elementRect = CGRectOffset(r, -win.origin.x, -win.origin.y);
    });
  });
}

- (void)updateShot {
  std::vector<Hole> holes;
  {
    std::lock_guard<std::mutex> lock(_m);
    holes = _shot.holes;
  }
  [self updateShot:holes];
}
- (void)updateShot:(const std::vector<Hole>&)holes {
  Shot s;
  s.sigma = std::min(kMaxScreenSigma, _sigma);
  s.gain = _gain;
  s.fullW = int(std::lround(_windowRect.size.width * _scale));
  s.fullH = int(std::lround(_windowRect.size.height * _scale));
  s.ox = std::clamp(int(std::lround((_region.origin.x - _windowRect.origin.x) * _scale)), 0, s.fullW - 1);
  s.oy = std::clamp(int(std::lround((_region.origin.y - _windowRect.origin.y) * _scale)), 0, s.fullH - 1);
  s.w = std::min(int(std::lround(_region.size.width * _scale)), s.fullW - s.ox);
  s.h = std::min(int(std::lround(_region.size.height * _scale)), s.fullH - s.oy);
  s.holes = holes;
  bool changed;
  {
    std::lock_guard<std::mutex> lock(_m);
    s.visible = _shot.visible;
    changed = s.sigma != _shot.sigma || s.gain != _shot.gain || s.ox != _shot.ox || s.oy != _shot.oy || s.w != _shot.w ||
              s.h != _shot.h || s.fullW != _shot.fullW || s.fullH != _shot.fullH || s.holes.size() != _shot.holes.size() ||
              (!s.holes.empty() && memcmp(s.holes.data(), _shot.holes.data(), s.holes.size() * sizeof(Hole)));
    if (changed) _shot = s;
  }
  if (!changed) return;
  if (_layer.contentsScale != _scale) _layer.contentsScale = _scale;
  if (int(_layer.drawableSize.width) != s.w || int(_layer.drawableSize.height) != s.h) _layer.drawableSize = CGSizeMake(s.w, s.h);
  CAMetalLayer* layer = _layer;
  dispatch_async(_render, ^{ [self draw:layer]; });
}

// ---- Drawing (render queue) ----
- (void)stream:(SCStream*)s didOutputSampleBuffer:(CMSampleBufferRef)b ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeScreen || !_renderGeneration) return;
  NSArray* info = (__bridge NSArray*)CMSampleBufferGetSampleAttachmentsArray(b, false);
  if ([info.firstObject[SCStreamFrameInfoStatus] integerValue] != SCFrameStatusComplete || !CMSampleBufferGetImageBuffer(b)) return;
  CFRetain(b);
  if (_last) CFRelease(_last);
  _last = b;
  __block CAMetalLayer* layer = nil;
  const unsigned gen = _renderGeneration;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (gen != self->_generation) return;
    layer = self->_layer;
    dispatch_async(self->_render, ^{ [self draw:layer]; });
  });
}

- (void)draw:(CAMetalLayer*)layer {
  if (!_last || !layer || !_renderGeneration) return;
  Shot s;
  {
    std::lock_guard<std::mutex> lock(_m);
    s = _shot;
  }
  IOSurfaceRef surface = CVPixelBufferGetIOSurface(CMSampleBufferGetImageBuffer(_last));
  if (!surface || !s.visible || s.w < 1 || s.h < 1) return;
  const int w = int(IOSurfaceGetWidth(surface)), h = int(IOSurfaceGetHeight(surface));
  if (w != s.fullW || h != s.fullH) return;  // a picture from before a resize
  @autoreleasepool {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                 width:NSUInteger(w)
                                                                                height:NSUInteger(h)
                                                                             mipmapped:NO];
    id<MTLTexture> src = [_filter.device newTextureWithDescriptor:d iosurface:surface plane:0];
    id<CAMetalDrawable> out = [layer nextDrawable];
    if (!src || !out || int(out.texture.width) != s.w || int(out.texture.height) != s.h) return;
    id<MTLCommandBuffer> cmd = [_filter.queue commandBuffer];
    if (!_filter.encode(cmd, src, s.ox, s.oy, s.w, s.h, s.sigma, s.gain, s.holes, out.texture)) return;
    const CMSampleBufferRef held = (CMSampleBufferRef)CFRetain(_last);  // its pixels stay valid until the GPU is done
    [cmd addCompletedHandler:^(id<MTLCommandBuffer>) { CFRelease(held); }];
    [cmd presentDrawable:out];
    [cmd commit];
  }
}

// ---- Sigma and gain ----
- (void)adjust:(int)key {
  switch (key) {
    case KeySigmaDown: _sigma = std::max(0.5, _sigma / 1.25); break;
    case KeySigmaUp: _sigma = std::min(50.0, _sigma * 1.25); break;
    case KeyGainDown: _gain = std::max(0.0, _gain - 1); break;
    case KeyGainUp: _gain = std::min(20.0, _gain + 1); break;
    case KeyDefaults: _sigma = kSigmaDefault, _gain = kGainDefault; break;
  }
  [NSUserDefaults.standardUserDefaults setDouble:_sigma forKey:@"sigma"];
  [NSUserDefaults.standardUserDefaults setDouble:_gain forKey:@"gain"];
  if (!_on) return;
  [self updateShot];
  [self showHud];
}

- (void)showHud {
  if (!_hud) {
    _hud = makePanel(NSMakeRect(0, 0, 380, 28), kButtonLevel, true);
    _hud.contentView = [[HFLabel alloc] initWithFrame:NSMakeRect(0, 0, 380, 28)];
  }
  HFLabel* l = (HFLabel*)_hud.contentView;
  l.text = [NSString stringWithFormat:@"High frequency   sigma %.3g screen px   gain %.3g", _sigma, _gain];
  l.needsDisplay = YES;
  const NSRect r = toCocoa(_region);
  [_hud setFrameOrigin:NSMakePoint(NSMidX(r) - 190, NSMaxY(r) - 12 - 28)];
  [_hud orderFrontRegardless];
  _hudUntil = CACurrentMediaTime() + 1.8;
}
@end

// ---- The floating button: click on/off, drag to move, right-click for the menu ----
@implementation HFButton
- (BOOL)acceptsFirstMouse:(NSEvent*)e { return YES; }
- (void)updateTrackingAreas {
  for (NSTrackingArea* a in self.trackingAreas) [self removeTrackingArea:a];
  [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:self.bounds
                                                     options:NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways
                                                       owner:self
                                                    userInfo:nil]];
  [super updateTrackingAreas];
}
- (void)mouseEntered:(NSEvent*)e { self.hover = YES, self.needsDisplay = YES; }
- (void)mouseExited:(NSEvent*)e { self.hover = NO, self.needsDisplay = YES; }
- (void)drawRect:(NSRect)dirty {
  auto rgb = [](int r, int g, int b, double a = 1) { return [NSColor colorWithSRGBRed:r / 255. green:g / 255. blue:b / 255. alpha:a]; };
  const double a = self.on || self.hover ? 0.94 : 0.75;
  NSBezierPath* p = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5) xRadius:13.5 yRadius:13.5];
  [(self.on ? (self.hover ? rgb(26, 48, 52, a) : rgb(19, 36, 40, a)) : (self.hover ? rgb(42, 46, 54, a) : rgb(26, 28, 33, a))) setFill];
  [p fill];
  [(self.on ? rgb(56, 214, 174) : self.hover ? rgb(130, 140, 155) : rgb(78, 84, 94)) setStroke];
  [p stroke];
  [(self.on ? rgb(56, 214, 174) : rgb(120, 128, 140)) setFill];
  [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(12, 10, 8, 8)] fill];
  NSDictionary* t = @{
    NSFontAttributeName : [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold],
    NSForegroundColorAttributeName : self.on ? rgb(242, 252, 249) : rgb(218, 224, 232)
  };
  const NSSize s = [@"HF" sizeWithAttributes:t];
  [@"HF" drawAtPoint:NSMakePoint(40 - s.width / 2 + 2, 14 - s.height / 2) withAttributes:t];
}
- (void)mouseDown:(NSEvent*)e {
  self.down = YES, self.dragged = NO;
  self.downAt = NSEvent.mouseLocation;
  self.startOrigin = self.window.frame.origin;
}
- (void)mouseDragged:(NSEvent*)e {
  const NSPoint p = NSEvent.mouseLocation;
  const CGFloat dx = p.x - self.downAt.x, dy = p.y - self.downAt.y;
  if (!self.dragged && std::hypot(dx, dy) < 5) return;
  self.dragged = YES;
  [self.window setFrameOrigin:NSMakePoint(self.startOrigin.x + dx, self.startOrigin.y + dy)];
}
- (void)mouseUp:(NSEvent*)e {
  if (!self.down) return;
  self.down = NO;
  if (self.dragged) [self.lens saveButton];
  else [self.lens toggleFromButton];
}
- (NSMenu*)menuForEvent:(NSEvent*)e { return [self.lens menu]; }
- (NSString*)accessibilityLabel { return @"High frequency view"; }
- (BOOL)isAccessibilityElement { return YES; }
- (NSAccessibilityRole)accessibilityRole { return NSAccessibilityButtonRole; }
- (BOOL)accessibilityPerformPress { return [self.lens toggleFromButton], YES; }
@end

@implementation HFPicker
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)e { return YES; }
- (void)resetCursorRects { [self addCursorRect:self.bounds cursor:NSCursor.crosshairCursor]; }
- (NSRect)box {
  return NSMakeRect(std::min(self.from.x, self.to.x), std::min(self.from.y, self.to.y), std::fabs(self.from.x - self.to.x),
                    std::fabs(self.from.y - self.to.y));
}
- (void)drawRect:(NSRect)dirty {
  [[NSColor colorWithWhite:0 alpha:0.12] setFill];  // not fully clear, so clicks land here
  NSRectFill(self.bounds);
  if (self.dragging) {
    [[NSColor colorWithWhite:1 alpha:0.08] setFill];
    NSRectFillUsingOperation(self.box, NSCompositingOperationSourceOver);
    [[NSColor colorWithSRGBRed:0.22 green:0.84 blue:0.68 alpha:1] setStroke];
    [NSBezierPath strokeRect:self.box];
  }
  drawLabel(NSMakeRect(NSMidX(self.bounds) - 270, NSMaxY(self.bounds) - 84, 540, 32), self.hint);
}
- (void)mouseDown:(NSEvent*)e { self.from = self.to = [self convertPoint:e.locationInWindow fromView:nil]; }
- (void)mouseDragged:(NSEvent*)e {
  self.to = [self convertPoint:e.locationInWindow fromView:nil];
  self.dragging = YES;
  self.needsDisplay = YES;
}
- (void)mouseUp:(NSEvent*)e {
  const NSRect r = [self.window convertRectToScreen:[self convertRect:self.box toView:nil]];
  const CGRect q = CGRectMake(r.origin.x, mainHeight() - NSMaxY(r), r.size.width, r.size.height);
  if (q.size.width >= 32 && q.size.height >= 32) [self.lens pickedBox:q];
  else [self.lens pickedPoint:q.origin];
}
- (void)rightMouseDown:(NSEvent*)e { [self.lens stopPicker]; }
- (void)cancelOperation:(id)s { [self.lens stopPicker]; }
- (void)keyDown:(NSEvent*)e {
  if (e.keyCode == kVK_Escape) [self.lens stopPicker];
}
@end

namespace hfview {

int runLens() {
  NSArray* running = [NSRunningApplication runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier ?: @""];
  for (NSRunningApplication* a in running)
    if (a.processIdentifier != getpid() && a.activationPolicy == NSApplicationActivationPolicyAccessory) return 0;  // already in the menu bar
  NSApplication* app = NSApplication.sharedApplication;
  app.activationPolicy = NSApplicationActivationPolicyAccessory;
  static HFLens* lens = [HFLens new];
  app.delegate = lens;
  [app run];
  return 0;
}

int lensSelfTest(int argc, char** argv) {
  if (argc != 8) return 2;
  const int w = std::atoi(argv[3]), h = std::atoi(argv[4]);
  const double sigma = std::atof(argv[5]), gain = std::atof(argv[6]);
  if (w <= 0 || h <= 0) return 2;
  std::vector<float> rgb(size_t(w) * h * 3), rgba(size_t(w) * h * 4, 1.f);
  std::ifstream in(argv[2], std::ios::binary);
  if (!in.read(reinterpret_cast<char*>(rgb.data()), std::streamsize(rgb.size() * 4))) return 1;
  for (size_t p = 0; p < size_t(w) * h; ++p)
    for (int k = 0; k < 3; ++k) rgba[p * 4 + k] = rgb[p * 3 + k];
  Filter f;
  std::string error;
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (!dev) dev = MTLCopyAllDevices().firstObject;  // no display session (ssh)
  if (!f.init(dev, MTLPixelFormatRGBA32Float, error)) return std::fprintf(stderr, "%s\n", error.c_str()), 1;
  MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                               width:NSUInteger(w)
                                                                              height:NSUInteger(h)
                                                                           mipmapped:NO];
  d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
  d.storageMode = dev.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
  id<MTLTexture> src = [dev newTextureWithDescriptor:d], dst = [dev newTextureWithDescriptor:d];
  const MTLRegion all = MTLRegionMake2D(0, 0, NSUInteger(w), NSUInteger(h));
  [src replaceRegion:all mipmapLevel:0 withBytes:rgba.data() bytesPerRow:NSUInteger(w) * 16];
  id<MTLCommandBuffer> cmd = [f.queue commandBuffer];
  if (!f.encode(cmd, src, 0, 0, w, h, sigma, gain, {}, dst)) return 1;
  if (d.storageMode == MTLStorageModeManaged) {
    id<MTLBlitCommandEncoder> b = [cmd blitCommandEncoder];
    [b synchronizeResource:dst];
    [b endEncoding];
  }
  [cmd commit];
  [cmd waitUntilCompleted];
  if (cmd.error) return std::fprintf(stderr, "%s\n", cmd.error.localizedDescription.UTF8String), 1;
  [dst getBytes:rgba.data() bytesPerRow:NSUInteger(w) * 16 fromRegion:all mipmapLevel:0];
  for (size_t p = 0; p < size_t(w) * h; ++p)
    for (int k = 0; k < 3; ++k) rgb[p * 3 + k] = rgba[p * 4 + k];
  std::ofstream(argv[7], std::ios::binary).write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size() * 4));
  return 0;
}

int lensProbe() {
  std::printf("capture=%s accessibility=%s metal=%s\n", CGPreflightScreenCaptureAccess() ? "yes" : "no",
              AXIsProcessTrusted() ? "yes" : "no", MTLCreateSystemDefaultDevice() ? "yes" : "no");
  return 0;
}

}  // namespace hfview
