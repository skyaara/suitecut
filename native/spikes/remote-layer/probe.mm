// SPDX-License-Identifier: MIT
// Remote-layer spike, engine side (throwaway, 2026-12-06). One CEF browser
// shown to another process in one of three ways:
//
//   --mode=osr-mach     today's path: windowless + shared texture, each paint
//                       converted to NV12 and sent by Mach message
//                       (media/surface_output.mm, compiled in unchanged).
//   --mode=osr-remote   windowless + shared texture, each paint blitted into a
//                       BGRA IOSurface ring set as the contents of a layer the
//                       probe publishes through its own remote CAContext.
//   --mode=windowed     an Alloy windowed browser in a window nobody sees. Its
//                       GPU process already publishes the page through a
//                       remote CAContext and the view hosts it with a
//                       CALayerHost; the probe reads that contextId
//                       (--publish=gpu) or wraps it in a context of its own
//                       (--publish=own).
//
// Reads one command per line on stdin, writes one event per line on stdout.
//   click X Y | down X Y | up X Y | move X Y | wheel X Y DY | key CHAR
//   resize W H | scale S | hide | show | navigate URL | js CODE
//   window offscreen|visible|behind|alpha0|orderedout|miniaturized
//   quit
// Events: "context ID W H SCALE", "stats paints=N", "log ...".
#import <Cocoa/Cocoa.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "include/cef_app.h"
#include "include/cef_application_mac.h"
#include "include/cef_client.h"
#include "include/cef_render_handler.h"
#include "include/wrapper/cef_library_loader.h"
#include "media/surface_output.h"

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

// The browser's window is never really key (nobody sees it), but Chromium
// gives a windowed page keyboard focus only in a key window.
@interface ProbeWindow : NSWindow
@property BOOL pretendKey;
@end
@implementation ProbeWindow
- (BOOL)isKeyWindow {
  return self.pretendKey || [super isKeyWindow];
}
- (BOOL)canBecomeKeyWindow {
  return YES;
}
@end

namespace {
uint32_t MainConnection() {
  using Fn = uint32_t (*)();
  static Fn fn = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
  return fn ? fn() : 0;
}
CAContext* NewRemoteContext() {
  return [CAContext contextWithCGSConnection:MainConnection()
                                     options:@{kCAContextCIFilterBehavior : @"ignore"}];
}
double NowMs() {
  static mach_timebase_info_data_t tb = [] {
    mach_timebase_info_data_t t;
    mach_timebase_info(&t);
    return t;
  }();
  return double(mach_absolute_time()) * tb.numer / tb.denom / 1e6;
}
void Emit(const char* format, ...) __attribute__((format(printf, 1, 2)));
void Emit(const char* format, ...) {
  va_list args;
  va_start(args, format);
  vfprintf(stdout, format, args);
  va_end(args);
  fputc('\n', stdout);
  fflush(stdout);
}

std::string g_mode = "windowed", g_publish = "gpu", g_port, g_url, g_window_state = "offscreen";
int g_width = 800, g_height = 600, g_fps = 60;
double g_scale = 1;
std::atomic<int> g_paints{0};

class Client;
CefRefPtr<CefBrowser> g_browser;
NSWindow* g_window = nil;
CAContext* g_context = nil;   // the context the host is given (osr-remote, publish=own)
CALayer* g_content = nil;     // osr-remote: the layer showing the page
CALayerHost* g_mirror = nil;  // publish=own: hosts the GPU process's context
uint32_t g_gpu_context = 0;
std::unique_ptr<suitecut::SurfaceOutput> g_output;

// ---- osr-remote: copy each paint into a ring the probe owns ----
struct Ring {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  id<MTLCommandQueue> queue = [device newCommandQueue];
  std::vector<IOSurfaceRef> surfaces;
  size_t next = 0;
  int width = 0, height = 0;
  IOSurfaceRef Take(int w, int h) {
    if (w != width || h != height) {
      for (auto s : surfaces) CFRelease(s);
      surfaces.clear();
      width = w, height = h;
      for (int i = 0; i < 4; ++i)
        surfaces.push_back(IOSurfaceCreate((__bridge CFDictionaryRef) @{
          (id)kIOSurfaceWidth : @(w),
          (id)kIOSurfaceHeight : @(h),
          (id)kIOSurfaceBytesPerElement : @4,
          (id)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
        }));
    }
    // Skip surfaces the window server still shows.
    for (size_t i = 0; i < surfaces.size(); ++i) {
      auto s = surfaces[(next + i) % surfaces.size()];
      if (!IOSurfaceIsInUse(s)) {
        next = (next + i + 1) % surfaces.size();
        return s;
      }
    }
    return nullptr;
  }
  id<MTLTexture> Texture(IOSurfaceRef s) {
    auto d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                width:IOSurfaceGetWidth(s)
                                                               height:IOSurfaceGetHeight(s)
                                                            mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModeShared;
    return [device newTextureWithDescriptor:d iosurface:s plane:0];
  }
};
Ring* g_ring = nullptr;
int g_dropped = 0;

void PublishSurface(IOSurfaceRef source, CefRect visible) {
  const int w = visible.width, h = visible.height;
  IOSurfaceRef target = g_ring->Take(w, h);
  if (!target) {
    ++g_dropped;
    return;
  }
  id<MTLCommandBuffer> buffer = [g_ring->queue commandBuffer];
  id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
  [blit copyFromTexture:g_ring->Texture(source)
            sourceSlice:0
            sourceLevel:0
           sourceOrigin:MTLOriginMake(visible.x, visible.y, 0)
             sourceSize:MTLSizeMake(w, h, 1)
              toTexture:g_ring->Texture(target)
       destinationSlice:0
       destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];
  [blit endEncoding];
  [buffer commit];
  [buffer waitUntilScheduled];
  [buffer waitUntilCompleted];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  g_content.contents = (__bridge id)target;
  g_content.contentsScale = g_scale;
  g_content.frame = CGRectMake(0, 0, w / g_scale, h / g_scale);
  [CATransaction commit];
  [CATransaction flush];
}

class Client : public CefClient,
               public CefRenderHandler,
               public CefLifeSpanHandler,
               public CefDisplayHandler {
 public:
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title) override {
    Emit("title %s", title.ToString().c_str());
  }
  CefRefPtr<CefRenderHandler> GetRenderHandler() override {
    return g_mode == "windowed" ? nullptr : this;
  }
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override {
    rect = CefRect(0, 0, g_width, g_height);
  }
  bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) override {
    info.device_scale_factor = static_cast<float>(g_scale);
    info.rect = info.available_rect = CefRect(0, 0, g_width, g_height);
    return true;
  }
  void OnPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList&, const void*, int,
               int) override {}
  void OnAcceleratedPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&,
                          const CefAcceleratedPaintInfo& info) override {
    if (type != PET_VIEW) return;
    ++g_paints;
    CefRect visible(info.extra.visible_rect.x, info.extra.visible_rect.y,
                    info.extra.visible_rect.width > 0 ? info.extra.visible_rect.width
                                                      : info.extra.coded_size.width,
                    info.extra.visible_rect.height > 0 ? info.extra.visible_rect.height
                                                       : info.extra.coded_size.height);
    auto surface = static_cast<IOSurfaceRef>(info.shared_texture_io_surface);
    if (g_mode == "osr-remote") {
      PublishSurface(surface, visible);
    } else if (g_mode == "osr-mach" && g_output) {
      if (g_output->Send(surface, {visible.x, visible.y, visible.width, visible.height}) ==
          suitecut::SurfaceOutput::Sent::closed)
        g_output.reset();
    }
  }
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
    g_browser = browser;
    Emit("log browser created mode=%s", g_mode.c_str());
  }
  void OnBeforeClose(CefRefPtr<CefBrowser>) override {
    g_browser = nullptr;
    CefQuitMessageLoop();
  }
  IMPLEMENT_REFCOUNTING(Client);
};
CefRefPtr<Client> g_client;

// ---- windowed: find the CALayerHost Chromium put under the view ----
NSView* FindView(NSView* view, NSString* name) {
  if ([NSStringFromClass([view class]) isEqualToString:name]) return view;
  for (NSView* child in view.subviews)
    if (NSView* found = FindView(child, name)) return found;
  return nil;
}

void EmitContext() {
  const uint32_t id = g_context ? g_context.contextId : g_gpu_context;
  Emit("context %u %d %d %g", id, g_width, g_height, g_scale);
}

void AllHosts(CALayer* layer, NSMutableArray* out) {
  if (!layer) return;
  if ([layer isKindOfClass:NSClassFromString(@"CALayerHost")]) [out addObject:layer];
  for (CALayer* child in layer.sublayers) AllHosts(child, out);
}

void PollGpuContext() {
  // After a cross-process navigation the old view's host stays behind with
  // id 0 for a while; take the newest host with an id.
  NSMutableArray* hosts = [NSMutableArray array];
  for (NSView* child in g_window.contentView.subviews) AllHosts(child.layer, hosts);
  static NSString* last = @"";
  NSMutableString* seen = [NSMutableString string];
  for (CALayerHost* h in hosts) [seen appendFormat:@"%u%s ", h.contextId, h.hidden ? "(hidden)" : ""];
  if (![seen isEqualToString:last]) {
    last = [seen copy];
    Emit("log layer hosts: %s", seen.UTF8String);
  }
  uint32_t id = 0;
  for (CALayerHost* h in hosts.reverseObjectEnumerator)
    if (h.contextId && !h.hidden) {
      id = h.contextId;
      break;
    }
  if (id == g_gpu_context) return;
  g_gpu_context = id;
  Emit("log gpu context %u (backing scale %g, window %s)", id, g_window.backingScaleFactor,
       g_window_state.c_str());
  if (g_publish == "own") {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    g_mirror.contextId = id;
    [CATransaction commit];
    [CATransaction flush];
    if (id) EmitContext();
  } else {
    EmitContext();
  }
}

void PlaceWindow(const std::string& state) {
  g_window_state = state;
  NSRect frame = NSMakeRect(0, 0, g_width, g_height);
  [g_window setAlphaValue:1];
  if (state == "offscreen") {
    // Far outside every display; a borderless window is not constrained.
    frame.origin = NSMakePoint(-20000, -20000);
    [g_window setFrame:frame display:NO];
    [g_window orderBack:nil];
  } else if (state == "visible") {
    frame.origin = NSMakePoint(900, 200);
    [g_window setFrame:frame display:YES];
    [g_window orderFront:nil];
  } else if (state == "behind") {
    frame.origin = NSMakePoint(100, 100);
    [g_window setFrame:frame display:YES];
    [g_window orderBack:nil];
  } else if (state == "alpha0") {
    frame.origin = NSMakePoint(100, 100);
    [g_window setFrame:frame display:YES];
    [g_window setAlphaValue:0];
    [g_window orderFront:nil];
  } else if (state == "orderedout") {
    [g_window orderOut:nil];
  } else if (state == "miniaturized") {
    [g_window miniaturize:nil];
  }
}

void Resize(int w, int h) {
  g_width = w, g_height = h;
  if (g_mode == "windowed") {
    NSRect frame = g_window.frame;
    frame.size = NSMakeSize(w, h);
    [g_window setFrame:frame display:YES];
    for (NSView* child in g_window.contentView.subviews) [child setFrame:NSMakeRect(0, 0, w, h)];
    if (g_publish == "own") g_mirror.frame = CGRectMake(0, 0, w, h);
  } else if (g_browser) {
    g_browser->GetHost()->WasResized();
  }
}

CefMouseEvent Mouse(int x, int y) {
  CefMouseEvent e;
  e.x = x, e.y = y;
  return e;
}

void Command(const std::string& line) {
  char verb[32] = {};
  sscanf(line.c_str(), "%31s", verb);
  const std::string v = verb;
  const std::string rest = line.size() > v.size() ? line.substr(v.size() + 1) : "";
  int x = 0, y = 0, dy = 0;
  if (v == "quit") {
    if (g_browser)
      g_browser->GetHost()->CloseBrowser(true);
    else
      CefQuitMessageLoop();
    return;
  }
  if (v == "window-at" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    [g_window setFrameOrigin:NSMakePoint(x, y)];
    [g_window orderBack:nil];
    Emit("log window at %d %d screen=%s scale=%g", x, y,
         g_window.screen ? g_window.screen.localizedName.UTF8String : "none",
         g_window.backingScaleFactor);
    return;
  }
  if (v == "dump") {
    std::function<void(NSView*, int)> views = [&](NSView* view, int depth) {
      Emit("log %*sview %s %s hidden=%d layer=%s", depth * 2, "", NSStringFromClass([view class]).UTF8String, NSStringFromRect(view.frame).UTF8String,
           view.hidden, NSStringFromClass([view.layer class]).UTF8String);
      std::function<void(CALayer*, int)> layers = [&](CALayer* layer, int d) {
        id contents = layer.contents;
        Emit("log %*slayer %s contents=%s %s", d * 2, "", NSStringFromClass([layer class]).UTF8String,
             contents ? NSStringFromClass([contents class]).UTF8String : "-",
             [layer isKindOfClass:NSClassFromString(@"CALayerHost")]
                 ? [NSString stringWithFormat:@"id=%u", ((CALayerHost*)layer).contextId].UTF8String
                 : "");
        for (CALayer* c in layer.sublayers) layers(c, d + 1);
      };
      if (view.layer) layers(view.layer, depth + 1);
      for (NSView* c in view.subviews) views(c, depth + 1);
    };
    views(g_window.contentView, 0);
    return;
  }
  if (v == "view-hidden") {
    for (NSView* child in g_window.contentView.subviews) [child setHidden:rest == "1"];
    Emit("log browser view hidden=%s", rest.c_str());
    return;
  }
  if (v == "gpu-pid") {
    Emit("log gpu context now %u", g_gpu_context);
    return;
  }
  if (v == "window") {
    PlaceWindow(rest);
    Emit("log window %s occlusion=%lu visible=%d", rest.c_str(),
         (unsigned long)g_window.occlusionState, g_window.isVisible);
    return;
  }
  if (!g_browser) return;
  auto host = g_browser->GetHost();
  if (v == "click" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    host->SendMouseClickEvent(Mouse(x, y), MBT_LEFT, false, 1);
    host->SendMouseClickEvent(Mouse(x, y), MBT_LEFT, true, 1);
  } else if (v == "down" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    host->SendMouseClickEvent(Mouse(x, y), MBT_LEFT, false, 1);
  } else if (v == "up" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    host->SendMouseClickEvent(Mouse(x, y), MBT_LEFT, true, 1);
  } else if (v == "move" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    host->SendMouseMoveEvent(Mouse(x, y), false);
  } else if (v == "wheel" && g_mode == "windowed" &&
             sscanf(rest.c_str(), "%d %d %d", &x, &y, &dy) == 3) {
    // Windowed: CEF's wheel call does nothing; give the view a native scroll
    // event. Without a window, locationInWindow is the CG point flipped by
    // the main screen's height, so aim it at the view's window coordinates.
    NSView* view = FindView(g_window.contentView, @"RenderWidgetHostViewCocoa");
    const CGFloat mainHeight = NSScreen.screens.firstObject.frame.size.height;
    CGEventRef cg = CGEventCreateScrollWheelEvent2(nullptr, kCGScrollEventUnitPixel, 1, dy, 0, 0);
    CGEventSetLocation(cg, CGPointMake(x, mainHeight - (g_height - y)));
    NSEvent* e = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);
    [view scrollWheel:e];
  } else if (v == "wheel" && sscanf(rest.c_str(), "%d %d %d", &x, &y, &dy) == 3) {
    host->SendMouseWheelEvent(Mouse(x, y), 0, dy);
  } else if (v == "key" && !rest.empty() && g_mode == "windowed") {
    // Windowed: hand Chromium's view the NSEvents a real keystroke makes.
    NSView* view = FindView(g_window.contentView, @"RenderWidgetHostViewCocoa");
    NSString* chars = [NSString stringWithUTF8String:rest.substr(0, 1).c_str()];
    for (NSEventType type : {NSEventTypeKeyDown, NSEventTypeKeyUp}) {
      NSEvent* e = [NSEvent keyEventWithType:type
                                    location:NSZeroPoint
                               modifierFlags:0
                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:g_window.windowNumber
                                     context:nil
                                  characters:chars
                 charactersIgnoringModifiers:chars
                                   isARepeat:NO
                                     keyCode:0];
      if (type == NSEventTypeKeyDown)
        [view keyDown:e];
      else
        [view keyUp:e];
    }
  } else if (v == "key" && !rest.empty()) {
    CefKeyEvent e;
    const char c = rest[0];
    e.windows_key_code = toupper(c);
    e.native_key_code = 0;
    e.character = e.unmodified_character = c;
    e.type = KEYEVENT_RAWKEYDOWN;
    host->SendKeyEvent(e);
    e.type = KEYEVENT_CHAR;
    host->SendKeyEvent(e);
    e.type = KEYEVENT_KEYUP;
    host->SendKeyEvent(e);
  } else if (v == "resize" && sscanf(rest.c_str(), "%d %d", &x, &y) == 2) {
    Resize(x, y);
  } else if (v == "scale") {
    g_scale = atof(rest.c_str());
    if (g_mode != "windowed") host->NotifyScreenInfoChanged();
    host->WasResized();
  } else if (v == "hide") {
    host->WasHidden(true);
  } else if (v == "show") {
    host->WasHidden(false);
  } else if (v == "navigate") {
    g_browser->GetMainFrame()->LoadURL(rest);
  } else if (v == "js") {
    g_browser->GetMainFrame()->ExecuteJavaScript(rest, "", 0);
  } else if (v == "focus") {
    if (g_mode == "windowed") {
      auto* window = (ProbeWindow*)g_window;
      window.pretendKey = YES;
      NSView* view = FindView(window.contentView, @"RenderWidgetHostViewCocoa");
      [window makeFirstResponder:view];
      [[NSNotificationCenter defaultCenter] postNotificationName:NSWindowDidBecomeKeyNotification
                                                          object:window];
      Emit("log focus view=%s first=%s", view ? "found" : "none",
           NSStringFromClass([window.firstResponder class]).UTF8String);
    }
    host->SetFocus(true);
  }
}

class App : public CefApp, public CefBrowserProcessHandler {
 public:
  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
  void OnContextInitialized() override {
    CefWindowInfo window;
    CefBrowserSettings settings;
    settings.background_color = CefColorSetARGB(255, 0, 0, 0);
    if (g_mode == "windowed") {
      g_window = [[ProbeWindow alloc] initWithContentRect:NSMakeRect(0, 0, g_width, g_height)
                                             styleMask:NSWindowStyleMaskBorderless
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
      g_window.releasedWhenClosed = NO;
      g_window.ignoresMouseEvents = YES;
      g_window.contentView.wantsLayer = YES;
      PlaceWindow(g_window_state);
      window.SetAsChild((__bridge void*)g_window.contentView, CefRect(0, 0, g_width, g_height));
      window.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
      if (g_publish == "own") {
        g_context = NewRemoteContext();
        CALayer* root = [CALayer layer];
        root.geometryFlipped = YES;
        g_mirror = [NSClassFromString(@"CALayerHost") layer];
        g_mirror.anchorPoint = CGPointZero;
        g_mirror.frame = CGRectMake(0, 0, g_width, g_height);
        [root addSublayer:g_mirror];
        g_context.layer = root;
      }
      [NSTimer scheduledTimerWithTimeInterval:0.02
                                      repeats:YES
                                        block:^(NSTimer*) { PollGpuContext(); }];
    } else {
      window.SetAsWindowless(0);
      window.shared_texture_enabled = true;
      settings.windowless_frame_rate = g_fps;
      if (g_mode == "osr-remote") {
        g_ring = new Ring();
        g_context = NewRemoteContext();
        CALayer* root = [CALayer layer];
        root.geometryFlipped = YES;
        g_content = [CALayer layer];
        g_content.anchorPoint = CGPointZero;
        g_content.contentsGravity = kCAGravityTopLeft;
        [root addSublayer:g_content];
        g_context.layer = root;
        EmitContext();
      } else if (g_mode == "osr-mach") {
        std::string error;
        g_output = suitecut::SurfaceOutput::Open(g_port, error);
        if (!g_output) Emit("log surface output failed: %s", error.c_str());
      }
    }
    CefBrowserHost::CreateBrowser(window, g_client, g_url, settings, nullptr, nullptr);
    [NSTimer scheduledTimerWithTimeInterval:1
                                    repeats:YES
                                      block:^(NSTimer*) {
                                        Emit("stats paints=%d dropped=%d", g_paints.exchange(0),
                                             g_dropped);
                                        g_dropped = 0;
                                      }];
    // Commands arrive on a background reader and run on the UI (main) thread.
    [[NSFileHandle fileHandleWithStandardInput]
        setReadabilityHandler:^(NSFileHandle* handle) {
          static std::string pending;
          NSData* data = handle.availableData;
          if (data.length == 0) {
            handle.readabilityHandler = nil;
            dispatch_async(dispatch_get_main_queue(), ^{ Command("quit"); });
            return;
          }
          pending.append(static_cast<const char*>(data.bytes), data.length);
          for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
            std::string line = pending.substr(0, end);
            pending.erase(0, end + 1);
            dispatch_async(dispatch_get_main_queue(), ^{ Command(line); });
          }
        }];
  }
  IMPLEMENT_REFCOUNTING(App);
};
}  // namespace

@interface ProbeApplication : NSApplication <CefAppProtocol> {
  BOOL handling_;
}
@end
@implementation ProbeApplication
- (BOOL)isHandlingSendEvent {
  return handling_;
}
- (void)setHandlingSendEvent:(BOOL)value {
  handling_ = value;
}
- (void)sendEvent:(NSEvent*)event {
  CefScopedSendingEvent scoped;
  [super sendEvent:event];
}
@end

int main(int argc, char** argv) {
  CefScopedLibraryLoader loader;
  if (!loader.LoadInMain()) return 1;
  std::string profile;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto value = [&](const char* key) -> const char* {
      const std::string k = std::string("--") + key + "=";
      return a.rfind(k, 0) == 0 ? argv[i] + k.size() : nullptr;
    };
    if (auto v = value("mode")) g_mode = v;
    if (auto v = value("publish")) g_publish = v;
    if (auto v = value("port")) g_port = v;
    if (auto v = value("url")) g_url = v;
    if (auto v = value("probe-profile")) profile = v;
    if (auto v = value("window")) g_window_state = v;
    if (auto v = value("width")) g_width = atoi(v);
    if (auto v = value("height")) g_height = atoi(v);
    if (auto v = value("fps")) g_fps = atoi(v);
    if (auto v = value("scale")) g_scale = atof(v);
  }
  if (profile.empty() || g_url.empty()) {
    fprintf(stderr, "usage: --probe-profile=DIR --url=URL [--mode=...]\n");
    return 2;
  }
  @autoreleasepool {
    [ProbeApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    CefMainArgs args(argc, argv);
    CefSettings settings;
    CefString(&settings.root_cache_path) = profile;
    settings.windowless_rendering_enabled = true;
    settings.log_severity = LOGSEVERITY_WARNING;
    CefRefPtr<App> app = new App();
    g_client = new Client();
    if (!CefInitialize(args, settings, app, nullptr)) return 1;
    Emit("log pid %d start %.1f", getpid(), NowMs());
    CefRunMessageLoop();
    g_client = nullptr;
    CefShutdown();
  }
  return 0;
}
