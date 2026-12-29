// DPX/OpenEXR file viewer for macOS: exact code values, High frequency view at full
// resolution, A/B compare. Same keys as the Windows viewer (windows/viewer/hfview.cpp):
// Left/Right or wheel = frame (Shift = 10), Home/End, H = view on/off, C = compare mode,
// [ ] = sigma, - + = gain, 0 = defaults, O = open A, Shift+O = open B, F = full screen.
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "../../common/frames.h"
#import "lens.h"

using namespace hfview;

enum Mode { ShowA, ShowB, Split, SideBySide };
static NSString* const kModes[] = {@"A", @"B", @"Split", @"Side by side"};
static NSString* ns(const std::wstring& s) {
  NSString* t = [NSString stringWithUTF8String:std::filesystem::path(s).string().c_str()] ?: @"";
  return [t stringByReplacingOccurrencesOfString:@"\\" withString:@"/"];
}

@interface HFFileView : NSView <NSDraggingDestination>
- (BOOL)open:(NSString*)path asB:(BOOL)b;
@end

@implementation HFFileView {
  Clip _a, _b;
  int _index;
  Mode _mode;
  double _sigma, _gain, _divider, _wheel;
  BOOL _original, _dragging;
}
- (instancetype)initWithFrame:(NSRect)r {
  if ((self = [super initWithFrame:r])) {
    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    [d registerDefaults:@{@"viewerSigma" : @(kSigmaDefault), @"viewerGain" : @(kGainDefault), @"viewerMode" : @(Split)}];
    _sigma = clampSigma([d doubleForKey:@"viewerSigma"]);
    _gain = clampGain([d doubleForKey:@"viewerGain"]);
    _mode = Mode(std::clamp<int>(int([d integerForKey:@"viewerMode"]), 0, 3));
    _divider = 0.5;
    [self registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
  }
  return self;
}
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
- (int)count { return int(std::max(_a.seq.files.size(), _b.seq.files.size())); }

- (void)refresh {
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  [d setDouble:_sigma forKey:@"viewerSigma"];
  [d setDouble:_gain forKey:@"viewerGain"];
  [d setInteger:_mode forKey:@"viewerMode"];
  self.needsDisplay = YES;
  if (_a.empty() && _b.empty()) return;
  NSString* t = ns((_a.empty() ? _b : _a).seq.label());
  if (!_a.empty() && !_b.empty()) t = [t stringByAppendingFormat:@"  |  %@  -  %@", ns(_b.seq.label()), kModes[_mode]];
  self.window.title = [t stringByAppendingFormat:@"  -  frame %d/%d  -  %@  sigma %.3g  gain %.3g", _index + 1, self.count,
                                                 _original ? @"Original" : @"High frequency", _sigma, _gain];
}

- (BOOL)open:(NSString*)path asB:(BOOL)b {
  Sequence seq;
  std::wstring error;
  if (!find_sequence(std::filesystem::path(path.fileSystemRepresentation).wstring(), seq, error)) {
    NSAlert* a = [NSAlert new];
    a.messageText = path.lastPathComponent;
    a.informativeText = ns(error);
    [a runModal];
    return NO;
  }
  Clip& c = b ? _b : _a;
  c = Clip();
  c.seq = seq;
  if (!b) _index = seq.start_index;
  _index = std::clamp(_index, 0, std::max(0, self.count - 1));
  if (b && _mode == ShowA) _mode = Split;
  [self refresh];
  return YES;
}
- (void)openPanel:(BOOL)b {
  NSOpenPanel* p = [NSOpenPanel openPanel];
  p.canChooseDirectories = YES;
  p.message = b ? @"Open B (compare)" : @"Open A";
  NSMutableArray* types = [NSMutableArray array];
  for (NSString* e in @[ @"dpx", @"exr" ])
    if (UTType* t = [UTType typeWithFilenameExtension:e]) [types addObject:t];
  p.allowedContentTypes = types;
  if ([p runModal] == NSModalResponseOK) [self open:p.URL.path asB:b];
}
- (void)openDocument:(id)s { [self openPanel:NO]; }

// ---- Drawing: unmanaged 8-bit values, no viewing transform ----
static NSRect fit(NSRect area, const Frame& f) {
  const double s = std::min(area.size.width / std::max(1, f.w), area.size.height / std::max(1, f.h));
  const double w = f.w * s, h = f.h * s;
  return NSMakeRect(area.origin.x + (area.size.width - w) / 2, area.origin.y + (area.size.height - h) / 2, w, h);
}
- (void)text:(NSString*)t in:(NSRect)r {
  NSMutableParagraphStyle* p = [NSMutableParagraphStyle new];
  p.alignment = NSTextAlignmentCenter;
  [t drawInRect:NSMakeRect(r.origin.x, NSMidY(r) - 50, r.size.width, 110)
      withAttributes:@{NSFontAttributeName : [NSFont systemFontOfSize:13], NSForegroundColorAttributeName : NSColor.labelColor, NSParagraphStyleAttributeName : p}];
}
- (void)draw:(Frame&)f in:(NSRect)r clip:(NSRect)clip {
  if (!_original) compute_view(f, _sigma, _gain);
  if (!f.error.empty()) return [self text:[NSString stringWithUTF8String:f.error.c_str()] in:clip];
  const std::vector<uint32_t> px = to_bgra(f, !_original);
  NSData* data = [NSData dataWithBytes:px.data() length:px.size() * 4];
  CGDataProviderRef provider = CGDataProviderCreateWithCFData((CFDataRef)data);
  // The window's own colour space: the values reach the screen without conversion.
  CGColorSpaceRef space = self.window.colorSpace.CGColorSpace ? CGColorSpaceRetain(self.window.colorSpace.CGColorSpace) : CGColorSpaceCreateDeviceRGB();
  CGImageRef image = CGImageCreate(size_t(f.w), size_t(f.h), 8, 32, size_t(f.w) * 4, space,
                                   CGBitmapInfo(uint32_t(kCGImageAlphaNoneSkipFirst) | uint32_t(kCGBitmapByteOrder32Little)), provider, nullptr, true,
                                   kCGRenderingIntentDefault);
  CGContextRef c = NSGraphicsContext.currentContext.CGContext;
  CGContextSaveGState(c);
  CGContextClipToRect(c, clip);
  CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
  CGContextTranslateCTM(c, 0, NSMaxY(r) + r.origin.y);
  CGContextScaleCTM(c, 1, -1);
  CGContextDrawImage(c, r, image);
  CGContextRestoreGState(c);
  CGImageRelease(image);
  CGColorSpaceRelease(space);
  CGDataProviderRelease(provider);
}
- (void)drawRect:(NSRect)dirty {
  const NSRect all = self.bounds;
  [NSColor.windowBackgroundColor setFill];
  NSRectFill(all);
  if (_a.empty() && _b.empty())
    return [self text:@"Drop a DPX or EXR frame or a sequence folder here, or press O.\nShift + drop (or Shift+O) opens a second one to compare.\n\n"
                      @"H view on/off   C compare mode   [ ] sigma   - + gain   0 defaults   F full screen"
                   in:all];
  const Mode mode = _b.empty() || _a.empty() ? ShowA : _mode;
  auto fa = (_a.empty() ? _b : _a).frame(_index), fb = _b.frame(_index);
  if (mode == SideBySide) {
    NSRect l = all, r = all;
    l.size.width = all.size.width / 2 - 2;
    r.origin.x = all.size.width / 2 + 2, r.size.width = l.size.width;
    [self draw:*fa in:fit(l, *fa) clip:l];
    [self draw:*fb in:fit(r, *fb) clip:r];
  } else if (mode == Split) {
    const NSRect r = fit(all, fa->error.empty() ? *fa : *fb);
    const double x = std::round(r.origin.x + r.size.width * _divider);
    [self draw:*fa in:r clip:NSMakeRect(0, 0, x, all.size.height)];
    [self draw:*fb in:r clip:NSMakeRect(x, 0, all.size.width - x, all.size.height)];
    [[NSColor colorWithSRGBRed:1 green:0.67 blue:0 alpha:1] setFill];
    NSRectFill(NSMakeRect(x, r.origin.y, 1, r.size.height));
  } else {
    Frame& f = mode == ShowB ? *fb : *fa;
    [self draw:f in:fit(all, f) clip:all];
  }
}

// ---- Input ----
- (void)step:(int)n {
  if (!self.count) return;
  _index = std::clamp(_index + n, 0, self.count - 1);
  [self refresh];
}
- (void)keyDown:(NSEvent*)e {
  if (e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) return [super keyDown:e];
  const BOOL shift = (e.modifierFlags & NSEventModifierFlagShift) != 0;
  const unichar k = e.charactersIgnoringModifiers.lowercaseString.length ? [e.charactersIgnoringModifiers.lowercaseString characterAtIndex:0] : 0;
  switch (k) {
    case NSLeftArrowFunctionKey: return [self step:shift ? -10 : -1];
    case NSRightArrowFunctionKey: return [self step:shift ? 10 : 1];
    case NSHomeFunctionKey: return [self step:-self.count];
    case NSEndFunctionKey: return [self step:self.count];
    case 'h': _original = !_original; break;
    case 'c': _mode = Mode((_mode + 1) % 4); break;
    case 'o': return [self openPanel:shift];
    case 'f': case NSF11FunctionKey: return [self.window toggleFullScreen:nil];
    case '[': case '{': _sigma = clampSigma(_sigma / 1.25); break;
    case ']': case '}': _sigma = clampSigma(_sigma * 1.25); break;
    case '-': case '_': _gain = clampGain(_gain - 1); break;
    case '=': case '+': _gain = clampGain(_gain + 1); break;
    case '0': _sigma = kSigmaDefault, _gain = kGainDefault; break;
    default: return [super keyDown:e];
  }
  [self refresh];
}
- (void)scrollWheel:(NSEvent*)e {
  _wheel += e.hasPreciseScrollingDeltas ? e.scrollingDeltaY / 20 : e.scrollingDeltaY;
  const int n = int(_wheel);
  if (n) _wheel -= n, [self step:-n];
}
- (void)setDivider:(NSEvent*)e {
  auto f = _a.frame(_index);
  if (!f || _b.empty() || _mode != Split) return;
  const NSRect r = fit(self.bounds, *f);
  _divider = std::clamp(([self convertPoint:e.locationInWindow fromView:nil].x - r.origin.x) / std::max(1., r.size.width), 0., 1.);
  self.needsDisplay = YES;
}
- (void)mouseDown:(NSEvent*)e { [self setDivider:e]; }
- (void)mouseDragged:(NSEvent*)e { [self setDivider:e]; }
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i { return NSDragOperationCopy; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)i {
  NSArray<NSURL*>* urls = [i.draggingPasteboard readObjectsForClasses:@[ NSURL.class ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  const BOOL shift = (NSEvent.modifierFlags & NSEventModifierFlagShift) != 0;
  for (NSUInteger n = 0; n < urls.count && n < 2; ++n) [self open:urls[n].path asB:shift || n == 1];
  return urls.count > 0;
}
@end

@interface HFViewerApp : NSObject <NSApplicationDelegate>
@property NSArray<NSString*>* paths;
@end
@implementation HFViewerApp {
  NSWindow* _window;
  HFFileView* _view;
}
- (void)applicationDidFinishLaunching:(NSNotification*)n {
  NSMenu* bar = [NSMenu new];
  NSMenu* app = [NSMenu new];
  [app addItemWithTitle:@"Quit High frequency view" action:@selector(terminate:) keyEquivalent:@"q"];
  [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = app;
  NSMenu* file = [[NSMenu alloc] initWithTitle:@"File"];
  [file addItemWithTitle:@"Open..." action:@selector(openDocument:) keyEquivalent:@"o"];
  [file addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
  [bar addItemWithTitle:@"File" action:nil keyEquivalent:@""].submenu = file;
  NSApp.mainMenu = bar;
  _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1280, 800)
                                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                                                  NSWindowStyleMaskResizable
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
  _window.releasedWhenClosed = NO;
  _window.title = @"High frequency view";
  _window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
  _view = [[HFFileView alloc] initWithFrame:NSMakeRect(0, 0, 1280, 800)];
  _window.contentView = _view;
  [_window center];
  [_window makeKeyAndOrderFront:nil];
  [_window makeFirstResponder:_view];
  [NSApp activateIgnoringOtherApps:YES];
  for (NSUInteger i = 0; i < self.paths.count && i < 2; ++i) [_view open:self.paths[i] asB:i == 1];
}
- (void)application:(NSApplication*)a openURLs:(NSArray<NSURL*>*)urls {
  for (NSUInteger i = 0; i < urls.count && i < 2; ++i) [_view open:urls[i].path asB:i == 1];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)a { return YES; }
@end

namespace hfview {
int runViewer(int argc, char** argv) {
  NSApplication* app = NSApplication.sharedApplication;
  app.activationPolicy = NSApplicationActivationPolicyRegular;
  static HFViewerApp* delegate = [HFViewerApp new];
  NSMutableArray* paths = [NSMutableArray array];
  for (int i = 1; i < argc; ++i)
    if (argv[i][0] != '-') [paths addObject:[NSFileManager.defaultManager stringWithFileSystemRepresentation:argv[i] length:strlen(argv[i])]];
  delegate.paths = paths;
  app.delegate = delegate;
  [app run];
  return 0;
}
}  // namespace hfview
