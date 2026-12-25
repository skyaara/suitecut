// SPDX-License-Identifier: MIT
#include "app/layer_window.h"
#include "app/native_menu.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <objc/runtime.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

// Private QuartzCore API, as Chromium declares it (ui/base/cocoa/remote_layer_api.h).
@interface CAContext : NSObject
+ (instancetype)contextWithCGSConnection:(uint32_t)connection options:(NSDictionary*)options;
@property(readonly) uint32_t contextId;
@property(retain) CALayer* layer;
@end
@interface CALayerHost : CALayer
@property uint32_t contextId;
@end
extern "C" NSString* const kCAContextCIFilterBehavior;

// Chromium gives a windowed page keyboard focus only while its window is
// key. This window is never really key (it is never ordered in); it says it
// is while its page is shown.
@interface SuiteCutLayerWindow : NSWindow
@property BOOL suitecutKey;
// Whether the app shows the page: a native menu opens only over a shown one.
@property BOOL suitecutShown;
@end

// The item a native menu's person chose; -1 for none.
@interface SuiteCutMenuTarget : NSObject
@property NSInteger chosen;
@end

@implementation SuiteCutMenuTarget
- (void)choose:(NSMenuItem*)item {
  self.chosen = item.tag;
}
@end

@implementation SuiteCutLayerWindow
- (BOOL)isKeyWindow {
  return self.suitecutKey;
}
- (BOOL)canBecomeKeyWindow {
  return YES;
}
// CEF ends a windowed browser by closing its top-level window
// (performClose:), which a borderless window ignores: the browser would
// never close. Taking the browser's view out of the window ends it; the
// window itself goes with the page's LayerWindow.
- (void)performClose:(id)sender {
  for (NSView* child in [self.contentView.subviews copy]) [child removeFromSuperview];
}
@end

namespace suitecut {
namespace {
uint32_t MainConnection() {
  using Fn = uint32_t (*)();
  static Fn fn = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
  return fn ? fn() : 0;
}

NSString* Text(const std::string& text) {
  NSString* value = [[NSString alloc] initWithBytes:text.data()
                                             length:text.size()
                                           encoding:NSUTF8StringEncoding];
  return value ?: @"";
}

NSView* FindView(NSView* view, NSString* name) {
  if ([NSStringFromClass([view class]) isEqualToString:name]) return view;
  for (NSView* child in view.subviews)
    if (NSView* found = FindView(child, name)) return found;
  return nil;
}

// Chromium's CALayerHosts under |layer| that would be drawn: a host in a
// hidden layer (a hidden view's) is left out.
void Hosts(CALayer* layer, NSMutableArray* out) {
  if (!layer || layer.hidden) return;
  static Class host = NSClassFromString(@"CALayerHost");
  if ([layer isKindOfClass:host]) [out addObject:layer];
  for (CALayer* child in layer.sublayers) Hosts(child, out);
}

// SUITECUT_LAYER_TRACE=<file>: each change of the hosts seen, for debugging.
void Trace(NSString* line) {
  static const char* path = getenv("SUITECUT_LAYER_TRACE");
  if (!path || !*path) return;
  if (FILE* file = std::fopen(path, "a")) {
    std::fprintf(file, "%.3f %s\n", NSProcessInfo.processInfo.systemUptime, line.UTF8String);
    std::fclose(file);
  }
}

void AllHosts(CALayer* layer, NSMutableString* out, int depth) {
  if (!layer) return;
  static Class host = NSClassFromString(@"CALayerHost");
  if ([layer isKindOfClass:host])
    [out appendFormat:@" [%u%s d%d]", ((CALayerHost*)layer).contextId,
                      layer.hidden ? " hidden" : "", depth];
  else if (layer.hidden)
    [out appendFormat:@" (hidden %@ d%d)",
                      NSStringFromClass(layer.delegate ? [layer.delegate class] : [layer class]),
                      depth];
  for (CALayer* child in layer.sublayers) AllHosts(child, out, depth + 1);
}

NSEventModifierFlags Flags(int modifiers) {
  NSEventModifierFlags flags = 0;
  if (modifiers & 1) flags |= NSEventModifierFlagOption;
  if (modifiers & 2) flags |= NSEventModifierFlagControl;
  if (modifiers & 4) flags |= NSEventModifierFlagCommand;
  if (modifiers & 8) flags |= NSEventModifierFlagShift;
  return flags;
}

// The characters a Mac keyboard gives a key with no text of its own.
unichar FunctionCharacter(const std::string& code) {
  static const std::map<std::string, unichar> characters{
      {"Enter", '\r'},
      {"NumpadEnter", 0x03},
      {"Tab", '\t'},
      {"Backspace", 0x7f},
      {"Escape", 0x1b},
      {"Space", ' '},
      {"ArrowUp", NSUpArrowFunctionKey},
      {"ArrowDown", NSDownArrowFunctionKey},
      {"ArrowLeft", NSLeftArrowFunctionKey},
      {"ArrowRight", NSRightArrowFunctionKey},
      {"Delete", NSDeleteFunctionKey},
      {"Home", NSHomeFunctionKey},
      {"End", NSEndFunctionKey},
      {"PageUp", NSPageUpFunctionKey},
      {"PageDown", NSPageDownFunctionKey},
      {"Insert", NSHelpFunctionKey},
      {"Help", NSHelpFunctionKey},
      {"ContextMenu", NSMenuFunctionKey},
      {"F1", NSF1FunctionKey},
      {"F2", NSF2FunctionKey},
      {"F3", NSF3FunctionKey},
      {"F4", NSF4FunctionKey},
      {"F5", NSF5FunctionKey},
      {"F6", NSF6FunctionKey},
      {"F7", NSF7FunctionKey},
      {"F8", NSF8FunctionKey},
      {"F9", NSF9FunctionKey},
      {"F10", NSF10FunctionKey},
      {"F11", NSF11FunctionKey},
      {"F12", NSF12FunctionKey},
      {"F13", NSF13FunctionKey},
      {"F14", NSF14FunctionKey},
      {"F15", NSF15FunctionKey},
      {"F16", NSF16FunctionKey},
      {"F17", NSF17FunctionKey},
      {"F18", NSF18FunctionKey},
      {"F19", NSF19FunctionKey},
      {"F20", NSF20FunctionKey},
  };
  const auto found = characters.find(code);
  return found == characters.end() ? 0 : found->second;
}

// A modifier key's own flag, for its flagsChanged: event.
NSEventModifierFlags ModifierFlag(const std::string& code) {
  if (code == "ShiftLeft" || code == "ShiftRight") return NSEventModifierFlagShift;
  if (code == "ControlLeft" || code == "ControlRight") return NSEventModifierFlagControl;
  if (code == "AltLeft" || code == "AltRight") return NSEventModifierFlagOption;
  if (code == "MetaLeft" || code == "MetaRight") return NSEventModifierFlagCommand;
  if (code == "CapsLock") return NSEventModifierFlagCapsLock;
  return 0;
}

bool NonCharacterKey(const std::string& code) {
  return code.starts_with("Arrow") || code == "Home" || code == "End" || code == "PageUp" ||
         code == "PageDown" || code == "Delete" || code == "Insert" || code == "Help" ||
         (code.size() >= 2 && code[0] == 'F' && std::isdigit(static_cast<unsigned char>(code[1])));
}

NSRange Range(int start, int end) {
  return start < 0 ? NSMakeRange(NSNotFound, 0)
                   : NSMakeRange(static_cast<NSUInteger>(start),
                                 static_cast<NSUInteger>(std::max(0, end - start)));
}
}  // namespace

int MacKeyCode(const std::string& code) {
  static const std::map<std::string, int> codes{
      {"KeyA", 0x00},
      {"KeyS", 0x01},
      {"KeyD", 0x02},
      {"KeyF", 0x03},
      {"KeyH", 0x04},
      {"KeyG", 0x05},
      {"KeyZ", 0x06},
      {"KeyX", 0x07},
      {"KeyC", 0x08},
      {"KeyV", 0x09},
      {"IntlBackslash", 0x0A},
      {"KeyB", 0x0B},
      {"KeyQ", 0x0C},
      {"KeyW", 0x0D},
      {"KeyE", 0x0E},
      {"KeyR", 0x0F},
      {"KeyY", 0x10},
      {"KeyT", 0x11},
      {"Digit1", 0x12},
      {"Digit2", 0x13},
      {"Digit3", 0x14},
      {"Digit4", 0x15},
      {"Digit6", 0x16},
      {"Digit5", 0x17},
      {"Equal", 0x18},
      {"Digit9", 0x19},
      {"Digit7", 0x1A},
      {"Minus", 0x1B},
      {"Digit8", 0x1C},
      {"Digit0", 0x1D},
      {"BracketRight", 0x1E},
      {"KeyO", 0x1F},
      {"KeyU", 0x20},
      {"BracketLeft", 0x21},
      {"KeyI", 0x22},
      {"KeyP", 0x23},
      {"Enter", 0x24},
      {"KeyL", 0x25},
      {"KeyJ", 0x26},
      {"Quote", 0x27},
      {"KeyK", 0x28},
      {"Semicolon", 0x29},
      {"Backslash", 0x2A},
      {"Comma", 0x2B},
      {"Slash", 0x2C},
      {"KeyN", 0x2D},
      {"KeyM", 0x2E},
      {"Period", 0x2F},
      {"Tab", 0x30},
      {"Space", 0x31},
      {"Backquote", 0x32},
      {"Backspace", 0x33},
      {"Escape", 0x35},
      {"MetaRight", 0x36},
      {"MetaLeft", 0x37},
      {"ShiftLeft", 0x38},
      {"CapsLock", 0x39},
      {"AltLeft", 0x3A},
      {"ControlLeft", 0x3B},
      {"ShiftRight", 0x3C},
      {"AltRight", 0x3D},
      {"ControlRight", 0x3E},
      {"Fn", 0x3F},
      {"F17", 0x40},
      {"NumpadDecimal", 0x41},
      {"NumpadMultiply", 0x43},
      {"NumpadAdd", 0x45},
      {"NumLock", 0x47},
      {"AudioVolumeUp", 0x48},
      {"AudioVolumeDown", 0x49},
      {"AudioVolumeMute", 0x4A},
      {"NumpadDivide", 0x4B},
      {"NumpadEnter", 0x4C},
      {"NumpadSubtract", 0x4E},
      {"F18", 0x4F},
      {"F19", 0x50},
      {"NumpadEqual", 0x51},
      {"Numpad0", 0x52},
      {"Numpad1", 0x53},
      {"Numpad2", 0x54},
      {"Numpad3", 0x55},
      {"Numpad4", 0x56},
      {"Numpad5", 0x57},
      {"Numpad6", 0x58},
      {"Numpad7", 0x59},
      {"F20", 0x5A},
      {"Numpad8", 0x5B},
      {"Numpad9", 0x5C},
      {"IntlYen", 0x5D},
      {"IntlRo", 0x5E},
      {"NumpadComma", 0x5F},
      {"F5", 0x60},
      {"F6", 0x61},
      {"F7", 0x62},
      {"F3", 0x63},
      {"F8", 0x64},
      {"F9", 0x65},
      {"Lang2", 0x66},
      {"F11", 0x67},
      {"Lang1", 0x68},
      {"F13", 0x69},
      {"F16", 0x6A},
      {"F14", 0x6B},
      {"F10", 0x6D},
      {"ContextMenu", 0x6E},
      {"F12", 0x6F},
      {"F15", 0x71},
      {"Insert", 0x72},
      {"Help", 0x72},
      {"Home", 0x73},
      {"PageUp", 0x74},
      {"Delete", 0x75},
      {"F4", 0x76},
      {"End", 0x77},
      {"F2", 0x78},
      {"PageDown", 0x79},
      {"F1", 0x7A},
      {"ArrowLeft", 0x7B},
      {"ArrowRight", 0x7C},
      {"ArrowDown", 0x7D},
      {"ArrowUp", 0x7E},
  };
  const auto found = codes.find(code);
  return found == codes.end() ? -1 : found->second;
}

struct LayerWindow::Impl {
  SuiteCutLayerWindow* window = nil;
  CAContext* context = nil;  // the engine's, whose id the app shows
  CALayerHost* inner = nil;  // hosts Chromium's context inside the engine's
  uint32_t chromium = 0;     // Chromium's context, the newest seen
  NSTimer* poll = nil;
  bool shown = false;
  // The order in which Chromium's contexts were first seen, for Find.
  std::map<uint32_t, uint64_t> seen;
  uint64_t seen_count = 0;
  NSString* traced = nil;
  // The wheel's sub-pixel scroll not yet sent: CG events take whole pixels.
  double rest_x = 0, rest_y = 0;
  std::function<void()> gone;

  NSView* Page() const {
    return window ? FindView(window.contentView, @"RenderWidgetHostViewCocoa") : nil;
  }

  // After a cross-process navigation the old view's host stays behind for a
  // while, and may come after the new one in the tree: take the context
  // seen most recently for the first time, among those still drawn.
  uint32_t Find() {
    NSMutableArray* hosts = [NSMutableArray array];
    for (NSView* child in window.contentView.subviews) Hosts(child.layer, hosts);
    uint32_t newest = 0;
    uint64_t newest_seen = 0;
    for (CALayerHost* host in hosts) {
      const uint32_t id = host.contextId;
      if (!id) continue;
      auto [entry, added] = seen.emplace(id, 0);
      if (added) entry->second = ++seen_count;
      if (entry->second >= newest_seen) {
        newest = id;
        newest_seen = entry->second;
      }
    }
    if (seen.size() > 64) {
      // Only the ids still in the tree need their order.
      std::map<uint32_t, uint64_t> kept;
      for (CALayerHost* host in hosts)
        if (const auto found = seen.find(host.contextId); found != seen.end()) kept.insert(*found);
      seen.swap(kept);
    }
    if (getenv("SUITECUT_LAYER_TRACE")) {
      NSMutableString* tree = [NSMutableString string];
      AllHosts(window.contentView.layer, tree, 0);
      if (![tree isEqualToString:traced]) {
        traced = tree;
        Trace([NSString
            stringWithFormat:@"%p chosen %u shown %d hosts%@", window, newest, shown, tree]);
      }
    }
    return newest;
  }

  // What the inner host shows: Chromium's context while the page is shown
  // and published, else nothing.
  void Target() {
    if (!inner) return;
    const uint32_t wanted = shown ? chromium : 0;
    if (inner.contextId == wanted) return;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    inner.contextId = wanted;
    [CATransaction commit];
  }

  void Look() {
    if (!window) return;
    const uint32_t found = Find();
    // A hidden view's host keeps the last id; keep showing it once the
    // view is back rather than blanking in between.
    if (found) chromium = found;
    Target();
  }

  void StartPolling() {
    if (poll) return;
    Impl* self = this;
    poll = [NSTimer timerWithTimeInterval:0.02
                                  repeats:YES
                                    block:^(NSTimer*) {
                                      self->Look();
                                    }];
    // Common modes: native menus and event tracking run their own loops.
    [[NSRunLoop mainRunLoop] addTimer:poll forMode:NSRunLoopCommonModes];
  }

  void StopPolling() {
    [poll invalidate];
    poll = nil;
  }

  void Size(CGSize size) {
    for (NSView* child in window.contentView.subviews)
      [child setFrame:NSMakeRect(0, 0, size.width, size.height)];
    if (inner) {
      [CATransaction begin];
      [CATransaction setDisableActions:YES];
      inner.frame = CGRectMake(0, 0, size.width, size.height);
      [CATransaction commit];
    }
  }

  // Makes the page the window's first responder and says the window is key.
  void Focus() {
    NSView* page = Page();
    if (!page) return;
    if (!window.suitecutKey) {
      window.suitecutKey = YES;
      [[NSNotificationCenter defaultCenter] postNotificationName:NSWindowDidBecomeKeyNotification
                                                          object:window];
    }
    if (window.firstResponder != page) [window makeFirstResponder:page];
  }

  void Unfocus() {
    if (!window.suitecutKey) return;
    window.suitecutKey = NO;
    [[NSNotificationCenter defaultCenter] postNotificationName:NSWindowDidResignKeyNotification
                                                        object:window];
  }
};

LayerWindow::LayerWindow(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<LayerWindow> LayerWindow::Create(int width, int height) {
  // The engine runs with the Prohibited policy, which may own no windows.
  if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited)
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
  auto impl = std::make_unique<Impl>();
  const NSRect frame = NSMakeRect(0, 0, std::max(1, width), std::max(1, height));
  impl->window = [[SuiteCutLayerWindow alloc] initWithContentRect:frame
                                                        styleMask:NSWindowStyleMaskBorderless
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
  NSWindow* window = impl->window;
  window.releasedWhenClosed = NO;
  window.ignoresMouseEvents = YES;
  window.excludedFromWindowsMenu = YES;
  window.animationBehavior = NSWindowAnimationBehaviorNone;
  window.collectionBehavior = NSWindowCollectionBehaviorTransient |
                              NSWindowCollectionBehaviorIgnoresCycle |
                              NSWindowCollectionBehaviorFullScreenNone;
  window.contentView.wantsLayer = YES;
  window.contentView.autoresizesSubviews = YES;
  // Never ordered in: this is the only state in which a page stays drawn
  // through cross-site navigations whatever the frame does.
  [window orderOut:nil];
  return std::unique_ptr<LayerWindow>(new LayerWindow(std::move(impl)));
}

LayerWindow::~LayerWindow() {
  if (auto gone = std::move(impl_->gone)) gone();
  Revoke();
  impl_->StopPolling();
  [impl_->window close];
  impl_->window = nil;
}

void* LayerWindow::ContentView() const { return (__bridge void*)impl_->window.contentView; }

uint32_t LayerWindow::Publish() {
  if (!impl_->context) {
    impl_->context = [CAContext contextWithCGSConnection:MainConnection()
                                                 options:@{kCAContextCIFilterBehavior : @"ignore"}];
    if (!impl_->context) return 0;
    CALayer* root = [CALayer layer];
    root.geometryFlipped = YES;
    root.anchorPoint = CGPointZero;
    CALayerHost* inner = [NSClassFromString(@"CALayerHost") layer];
    inner.anchorPoint = CGPointZero;
    const NSSize size = impl_->window.contentView.frame.size;
    inner.frame = CGRectMake(0, 0, size.width, size.height);
    [root addSublayer:inner];
    impl_->inner = inner;
    impl_->context.layer = root;
  }
  impl_->StartPolling();
  impl_->Look();
  return impl_->context.contextId;
}

void LayerWindow::Revoke() {
  impl_->StopPolling();
  if (impl_->inner) {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    impl_->inner.contextId = 0;
    [impl_->inner removeFromSuperlayer];
    [CATransaction commit];
  }
  impl_->inner = nil;
  if (impl_->context) impl_->context.layer = nil;
  impl_->context = nil;
  [CATransaction flush];
}

bool LayerWindow::Published() const { return impl_->context != nil; }

double LayerWindow::Place(const Rect& screen) {
  NSRect frame =
      NSMakeRect(screen.x, screen.y, std::max(1.0, screen.width), std::max(1.0, screen.height));
  // Set while ordered out; a borderless window isn't constrained to a screen.
  [impl_->window setFrame:frame display:NO];
  impl_->Size(impl_->window.contentView.frame.size);
  return Scale();
}

double LayerWindow::Scale() const { return impl_->window.backingScaleFactor; }
int LayerWindow::Width() const {
  return static_cast<int>(std::lround(impl_->window.contentView.frame.size.width));
}
int LayerWindow::Height() const {
  return static_cast<int>(std::lround(impl_->window.contentView.frame.size.height));
}

void LayerWindow::OnDestroy(std::function<void()> gone) { impl_->gone = std::move(gone); }

void LayerWindow::SetShown(bool shown) {
  impl_->shown = shown;
  impl_->window.suitecutShown = shown;
  if (shown)
    impl_->Focus();
  else
    impl_->Unfocus();
  impl_->Look();
}

bool LayerWindow::Shown() const { return impl_->shown; }

void LayerWindow::SetDrawing(bool drawing) {
  for (NSView* child in impl_->window.contentView.subviews) [child setHidden:!drawing];
  if (drawing && impl_->shown) impl_->Focus();
  impl_->Look();
}

void LayerWindow::Retarget() { impl_->Look(); }

bool LayerWindow::SendKey(const Key& key) {
  NSView* page = impl_->Page();
  if (!page) return false;
  if (impl_->shown) impl_->Focus();
  const int code = MacKeyCode(key.code);
  NSEventModifierFlags flags = Flags(key.modifiers);
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  if (const auto own = ModifierFlag(key.code)) {
    // A modifier key alone is a flagsChanged: event carrying the new state.
    flags = key.down ? flags | own : flags & ~own;
    NSEvent* event = [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                                      location:NSZeroPoint
                                 modifierFlags:flags
                                     timestamp:now
                                  windowNumber:impl_->window.windowNumber
                                       context:nil
                                    characters:@""
                   charactersIgnoringModifiers:@""
                                     isARepeat:NO
                                       keyCode:static_cast<unsigned short>(std::max(0, code))];
    [page flagsChanged:event];
    return true;
  }
  NSString* characters = Text(key.text);
  NSString* unmodified = Text(key.unmodified_text.empty() ? key.text : key.unmodified_text);
  if (!characters.length) {
    if (const unichar function = FunctionCharacter(key.code)) {
      characters = unmodified = [NSString stringWithCharacters:&function length:1];
    } else if (key.key.size() == 1) {
      // A letter with Control or Command: the key itself.
      characters = unmodified = Text(key.key);
    }
  }
  if (NonCharacterKey(key.code)) flags |= NSEventModifierFlagFunction;
  if (key.code.starts_with("Arrow") || key.code.starts_with("Numpad"))
    flags |= NSEventModifierFlagNumericPad;
  NSEvent* event = [NSEvent keyEventWithType:key.down ? NSEventTypeKeyDown : NSEventTypeKeyUp
                                    location:NSZeroPoint
                               modifierFlags:flags
                                   timestamp:now
                                windowNumber:impl_->window.windowNumber
                                     context:nil
                                  characters:characters
                 charactersIgnoringModifiers:unmodified
                                   isARepeat:key.repeat
                                     keyCode:static_cast<unsigned short>(std::max(0, code))];
  if (!event) return false;
  if (key.down)
    [page keyDown:event];
  else
    [page keyUp:event];
  return true;
}

bool LayerWindow::SendWheel(const Wheel& wheel) {
  NSView* page = impl_->Page();
  if (!page) return false;
  auto& rest_x = impl_->rest_x;
  auto& rest_y = impl_->rest_y;
  if (wheel.phase == "mayBegin" || wheel.phase == "began" || wheel.phase == "ended" ||
      wheel.phase == "cancelled" || wheel.momentum == "began" || wheel.momentum == "ended")
    rest_x = rest_y = 0;
  // The event carries 32-bit deltas, and converting a larger or non-finite
  // double to one is undefined.
  const auto bounded = [](double value) {
    return std::isfinite(value) ? std::clamp(value, -2147483648.0, 2147483647.0) : 0.0;
  };
  // CG's deltas are positive up and left; the DOM's down and right.
  const double x = bounded(-wheel.delta_x + rest_x), y = bounded(-wheel.delta_y + rest_y);
  const double whole_x = std::trunc(x), whole_y = std::trunc(y);
  rest_x = x - whole_x;
  rest_y = y - whole_y;
  CGEventRef cg = CGEventCreateScrollWheelEvent2(nullptr, kCGScrollEventUnitPixel, 2,
                                                 static_cast<int32_t>(whole_y),
                                                 static_cast<int32_t>(whole_x), 0);
  if (!cg) return false;
  // A mouse wheel's notches are lines to Chromium, which animates them; a
  // trackpad's are exact pixels.
  CGEventSetIntegerValueField(cg, kCGScrollWheelEventIsContinuous, wheel.precise ? 1 : 0);
  if (!wheel.precise) {
    // Chromium reads a notch's pixels as lines of 40.
    CGEventSetDoubleValueField(cg, kCGScrollWheelEventFixedPtDeltaAxis1, whole_y / 40);
    CGEventSetDoubleValueField(cg, kCGScrollWheelEventFixedPtDeltaAxis2, whole_x / 40);
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventDeltaAxis1,
                                static_cast<int64_t>(std::lround(whole_y / 40)));
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventDeltaAxis2,
                                static_cast<int64_t>(std::lround(whole_x / 40)));
  }
  static const std::map<std::string, int64_t> phases{{"began", kCGScrollPhaseBegan},
                                                     {"changed", kCGScrollPhaseChanged},
                                                     {"ended", kCGScrollPhaseEnded},
                                                     {"cancelled", kCGScrollPhaseCancelled},
                                                     {"mayBegin", kCGScrollPhaseMayBegin}};
  static const std::map<std::string, int64_t> momenta{{"began", kCGMomentumScrollPhaseBegin},
                                                      {"changed", kCGMomentumScrollPhaseContinue},
                                                      {"ended", kCGMomentumScrollPhaseEnd}};
  if (const auto found = phases.find(wheel.phase); found != phases.end())
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventScrollPhase, found->second);
  if (const auto found = momenta.find(wheel.momentum); found != momenta.end())
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventMomentumPhase, found->second);
  CGEventSetFlags(cg, static_cast<CGEventFlags>(Flags(wheel.modifiers)));
  // Aim at the view's point. An event with no window reports its screen
  // point as locationInWindow; with one, its point in that window. Make
  // whichever it is land on the point.
  const NSPoint wanted = NSMakePoint(wheel.x, page.frame.size.height - wheel.y);
  const CGFloat primary = NSScreen.screens.firstObject.frame.size.height;
  CGEventSetLocation(cg, CGPointMake(wanted.x, primary - wanted.y));
  NSEvent* event = [NSEvent eventWithCGEvent:cg];
  if (event && (event.locationInWindow.x != wanted.x || event.locationInWindow.y != wanted.y)) {
    const NSPoint got = event.locationInWindow;
    CGEventSetLocation(
        cg, CGPointMake(wanted.x + (wanted.x - got.x), primary - wanted.y - (wanted.y - got.y)));
    event = [NSEvent eventWithCGEvent:cg];
  }
  CFRelease(cg);
  if (!event) return false;
  [page scrollWheel:event];
  return true;
}

bool LayerWindow::InsertText(const std::string& text) {
  NSView* page = impl_->Page();
  if (!page || ![page conformsToProtocol:@protocol(NSTextInputClient)]) return false;
  if (impl_->shown) impl_->Focus();
  [(id<NSTextInputClient>)page insertText:Text(text) replacementRange:NSMakeRange(NSNotFound, 0)];
  return true;
}

bool LayerWindow::SetComposition(const std::string& text, int selection_start, int selection_end,
                                 int replacement_start, int replacement_end) {
  NSView* page = impl_->Page();
  if (!page || ![page conformsToProtocol:@protocol(NSTextInputClient)]) return false;
  if (impl_->shown) impl_->Focus();
  NSString* marked = Text(text);
  const NSRange selection =
      selection_start < 0 ? NSMakeRange(marked.length, 0) : Range(selection_start, selection_end);
  [(id<NSTextInputClient>)page setMarkedText:[[NSAttributedString alloc] initWithString:marked]
                               selectedRange:selection
                            replacementRange:Range(replacement_start, replacement_end)];
  return true;
}

bool LayerWindow::CommitComposition(const std::string& text, int replacement_start,
                                    int replacement_end) {
  NSView* page = impl_->Page();
  if (!page || ![page conformsToProtocol:@protocol(NSTextInputClient)]) return false;
  if (impl_->shown) impl_->Focus();
  [(id<NSTextInputClient>)page insertText:Text(text)
                         replacementRange:Range(replacement_start, replacement_end)];
  return true;
}

bool LayerWindow::CancelComposition() {
  NSView* page = impl_->Page();
  if (!page || ![page conformsToProtocol:@protocol(NSTextInputClient)]) return false;
  // Empty marked text ends the composition without inserting it.
  [(id<NSTextInputClient>)page setMarkedText:@""
                               selectedRange:NSMakeRange(0, 0)
                            replacementRange:NSMakeRange(NSNotFound, 0)];
  return true;
}

std::string LayerWindow::Describe() const {
  const NSRect frame = impl_->window.frame;
  NSView* page = impl_->Page();
  char text[512];
  std::snprintf(text, sizeof(text),
                "{\"frame\":[%g,%g,%g,%g],\"scale\":%g,\"visible\":%s,\"key\":%s,"
                "\"firstResponder\":%s,\"view\":%s,\"published\":%s,\"context\":%u,"
                "\"inner\":%u,\"chromium\":%u,\"shown\":%s}",
                frame.origin.x, frame.origin.y, frame.size.width, frame.size.height,
                impl_->window.backingScaleFactor, impl_->window.isVisible ? "true" : "false",
                impl_->window.suitecutKey ? "true" : "false",
                page && impl_->window.firstResponder == page ? "true" : "false",
                page ? (page.hidden ? "\"hidden\"" : "\"shown\"") : "null",
                impl_->context ? "true" : "false", impl_->context ? impl_->context.contextId : 0,
                impl_->inner ? impl_->inner.contextId : 0, impl_->chromium,
                impl_->shown ? "true" : "false");
  return text;
}
namespace {
NSMenu* NativeMenu(NSArray* items, SuiteCutMenuTarget* target, int depth) {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
  menu.autoenablesItems = NO;
  for (NSDictionary* item in items) {
    if (![item isKindOfClass:NSDictionary.class]) continue;
    NSString* type = item[@"type"];
    if ([type isEqual:@"separator"]) {
      // No separator first, last or twice, as a menu with hidden items has.
      if (menu.numberOfItems && !menu.itemArray.lastObject.separatorItem)
        [menu addItem:NSMenuItem.separatorItem];
      continue;
    }
    NSString* label = [item[@"label"] isKindOfClass:NSString.class] ? item[@"label"] : @"";
    NSMenuItem* entry = [[NSMenuItem alloc] initWithTitle:label action:nil keyEquivalent:@""];
    entry.enabled = [item[@"enabled"] boolValue];
    if ([type isEqual:@"submenu"]) {
      NSArray* sub = [item[@"items"] isKindOfClass:NSArray.class] ? item[@"items"] : @[];
      entry.submenu = depth < 8 ? NativeMenu(sub, target, depth + 1) : nil;
    } else if ([type isEqual:@"header"]) {
      entry.enabled = NO;
    } else {
      entry.target = target;
      entry.action = @selector(choose:);
      entry.tag = [item[@"id"] integerValue];
    }
    if ([item[@"checked"] boolValue]) entry.state = NSControlStateValueOn;
    [menu addItem:entry];
  }
  while (menu.numberOfItems && menu.itemArray.lastObject.separatorItem)
    [menu removeItemAtIndex:menu.numberOfItems - 1];
  return menu;
}
}  // namespace

namespace {
// The layer window a native menu is tracking over, if any: AppKit tracks one
// menu at a time.
__weak NSWindow* g_menu_window = nil;

// Whether a native menu may open over |view| now: in a layer window, only
// while the app shows the page.
bool MenuMayOpen(NSView* view) {
  NSWindow* window = view.window;
  if (!window) return false;
  if (![window isKindOfClass:SuiteCutLayerWindow.class]) return true;
  return static_cast<SuiteCutLayerWindow*>(window).suitecutShown;
}
}  // namespace

bool NativeMenuOver(void* content_view) {
  NSWindow* window = g_menu_window;
  return window && window.contentView == (__bridge NSView*)content_view;
}

void PopUpNativeMenu(void* handle, const std::string& items, double x, double y,
                     std::function<void(int chosen)> done) {
  NSView* view = (__bridge NSView*)handle;
  NSData* data = [NSData dataWithBytes:items.data() length:items.size()];
  NSArray* list = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  if (!view.window || ![list isKindOfClass:NSArray.class]) {
    done(-1);
    return;
  }
  SuiteCutMenuTarget* target = [[SuiteCutMenuTarget alloc] init];
  target.chosen = -1;
  NSMenu* menu = NativeMenu(list, target, 0);
  if (!menu.numberOfItems) {
    done(-1);
    return;
  }
  const NSPoint at =
      view.isFlipped ? NSMakePoint(x, y) : NSMakePoint(x, view.bounds.size.height - y);
  // Shown from the run loop, not inside the caller (CEF's menu callback):
  // the menu tracks in a loop of its own until it closes. Common modes, so
  // it runs inside another menu's or a drag's loop too.
  auto finish = std::make_shared<std::function<void(int)>>(std::move(done));
  CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
    // The app may have hidden the view since the press.
    if (!MenuMayOpen(view)) return (*finish)(-1);
    g_menu_window = view.window;
    [menu popUpMenuPositioningItem:nil atLocation:at inView:view];
    g_menu_window = nil;
    (*finish)(static_cast<int>(target.chosen));
  });
  CFRunLoopWakeUp(CFRunLoopGetMain());
}

void InterceptSelectMenus(
    std::function<bool(void* view, std::function<void(bool show)> decide)> take) {
  using Take = std::function<bool(void*, std::function<void(bool)>)>;
  static Take* handler = nullptr;
  if (handler) return;
  handler = new Take(std::move(take));
  // Chromium's runner (content/browser/renderer_host/webmenurunner_mac.mm)
  // runs the menu synchronously and reports a choice only when one was made:
  // returning without running it is a dismissal.
  Class runner = objc_getClass("WebMenuRunner");
  SEL run = @selector(runMenuInView:withBounds:initialIndex:);
  Method method = runner ? class_getInstanceMethod(runner, run) : nullptr;
  if (!method || method_getNumberOfArguments(method) != 5) {
    Trace(@"no WebMenuRunner to intercept");
    return;
  }
  using Run = void (*)(id, SEL, NSView*, NSRect, int);
  static Run original = reinterpret_cast<Run>(method_getImplementation(method));
  IMP replacement = imp_implementationWithBlock(^(id self, NSView* view, NSRect bounds, int index) {
    auto decision = std::make_shared<int>(-1);
    const bool waits = (*handler)((__bridge void*)view, [decision](bool show) {
      if (*decision < 0) *decision = show ? 1 : 0;
    });
    // The caller lets the application's tasks run in a nested loop here, as
    // the menu's own would: the decision comes from one.
    const NSTimeInterval deadline = NSProcessInfo.processInfo.systemUptime + 1;
    while (waits && *decision < 0 && NSProcessInfo.processInfo.systemUptime < deadline)
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    // Not shown either when the app hid the view meanwhile.
    if ((waits && *decision != 1) || !MenuMayOpen(view)) {
      Trace(@"select menu not shown");
      return;
    }
    Trace(@"select menu shown");
    g_menu_window = view.window;
    original(self, run, view, bounds, index);
    g_menu_window = nil;
  });
  method_setImplementation(method, replacement);
}

bool ViewIsIn(void* view, void* ancestor) {
  NSView* inner = (__bridge NSView*)view;
  NSView* outer = (__bridge NSView*)ancestor;
  return inner && outer && [inner isDescendantOf:outer];
}
}  // namespace suitecut
