// SPDX-License-Identifier: MIT
// An embedding app's window on a shared session's tab, shown through either
// view sink, for measuring and checking them side by side:
//
//   --sink layer   tabs.open {sink:"remote-layer"}, view.attach with the
//                  window's screenRect; the engine's context id is shown with
//                  a CALayerHost, and view.place follows the window.
//   --sink mach    tabs.open, view.attach {mach-bootstrap, format:"bgra",
//                  fps}; each IOSurface is set as a layer's contents, as the
//                  embed kit does.
//
// Tests:
//   latency  N presses (or keys) on toggle.html; each from sending the input
//            to ScreenCaptureKit's display time of the first frame of this
//            window whose centre flipped colour. Only this window is captured.
//   fps      anim.html for --seconds: the page's requestAnimationFrame rate
//            (its title), CPU of the engine's process tree and of this host
//            (proc_pid_rusage) and GPU utilisation (IOAccelerator).
//   tabs     lists the session's tabs and closes them, between runs.
//   checks   layer sink only, on checks.html: keys, text, IME, wheel with
//            phases, a <select>'s native menu over the window, and a
//            cross-site navigation after the window moved, view.screenshot,
//            hiding, showing and detaching. One JSON line each.
//
//   clang++ -std=c++20 -O2 -fobjc-arc native/client/tools/remote_layer_bench.mm \
//     -framework Cocoa -framework QuartzCore -framework IOSurface \
//     -framework ScreenCaptureKit -framework CoreMedia -framework CoreVideo \
//     -o remote-layer-bench
//   python3 -m http.server 8765 -d native/client/tools/remote_layer_pages &
//   remote-layer-bench --session NAME --session-dir DIR --sink layer|mach
//     --test latency|fps|checks|tabs --base http://127.0.0.1:8765/
//     [--other http://localhost:8765/] [--count 40] [--input click|key]
//     [--seconds 10] [--fps 120] [--width 800 --height 600] [--x 200 --y 200]
//
// The session must allow http (`--allow-schemes http,https,data`). CALayerHost
// is private QuartzCore API; this tool is for measurement, not shipping.
#import <Cocoa/Cocoa.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

// Work for the main thread through its run loop, not the main queue: the
// checks and the fps test wait in nested run loops inside main-queue blocks,
// which a main-queue block can't run in.
static void OnMain(dispatch_block_t block) {
  CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, block);
  CFRunLoopWakeUp(CFRunLoopGetMain());
}

@interface CALayerHost : CALayer
@property uint32_t contextId;
@end

namespace {
double TickNs() {
  static const double scale = [] {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return double(info.numer) / info.denom;
  }();
  return scale;
}
double MsFrom(uint64_t ticks) { return ticks * TickNs() / 1e6; }

void Out(NSDictionary* line) {
  NSData* data = [NSJSONSerialization dataWithJSONObject:line
                                                 options:NSJSONWritingSortedKeys
                                                   error:nil];
  std::fwrite(data.bytes, 1, data.length, stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}
[[noreturn]] void Fail(NSString* what) {
  std::fprintf(stderr, "remote-layer-bench: %s\n", what.UTF8String);
  std::exit(1);
}

// One session connection, used from one serial queue.
class Connection {
 public:
  explicit Connection(const std::string& path) {
    fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof address.sun_path) Fail(@"socket path too long");
    std::strcpy(address.sun_path, path.c_str());
    if (connect(fd_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0)
      Fail([NSString stringWithFormat:@"cannot connect to %s", path.c_str()]);
  }
  // The whole reply: ok, result or error.
  NSDictionary* Call(NSString* op, NSDictionary* params) {
    NSDictionary* message = @{@"v" : @1, @"id" : @(++id_), @"op" : op, @"params" : params};
    NSData* body = [NSJSONSerialization dataWithJSONObject:message options:0 error:nil];
    uint32_t length = uint32_t(body.length);
    Write(&length, 4);
    Write(body.bytes, body.length);
    for (;;) {
      Read(&length, 4);
      std::vector<char> bytes(length);
      Read(bytes.data(), length);
      NSDictionary* reply =
          [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:bytes.data() length:length]
                                          options:0
                                            error:nil];
      if ([reply[@"id"] isEqual:@(id_)]) return reply;
    }
  }
  NSDictionary* Result(NSString* op, NSDictionary* params) {
    NSDictionary* reply = Call(op, params);
    if (![reply[@"ok"] boolValue])
      Fail([NSString stringWithFormat:@"%@ failed: %@", op, reply[@"error"]]);
    return reply[@"result"];
  }

 private:
  void Write(const void* data, size_t size) {
    for (size_t done = 0; done < size;) {
      const auto n = write(fd_, static_cast<const char*>(data) + done, size - done);
      if (n <= 0) Fail(@"socket write failed");
      done += size_t(n);
    }
  }
  void Read(void* data, size_t size) {
    for (size_t done = 0; done < size;) {
      const auto n = read(fd_, static_cast<char*>(data) + done, size - done);
      if (n <= 0) Fail(@"socket closed");
      done += size_t(n);
    }
  }
  int fd_ = -1;
  int id_ = 0;
};

void Tree(pid_t pid, std::vector<pid_t>& out) {
  out.push_back(pid);
  std::vector<pid_t> children(256);
  const int count = proc_listchildpids(pid, children.data(), int(children.size() * sizeof(pid_t)));
  for (int i = 0; i < count; ++i)
    if (children[i] > 0) Tree(children[i], out);
}
double CpuMs(const std::vector<pid_t>& pids) {
  double total = 0;
  for (const pid_t pid : pids) {
    rusage_info_v2 info{};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&info)) == 0)
      total += (info.ri_user_time + info.ri_system_time) * TickNs() / 1e6;
  }
  return total;
}
int GpuPercent() {
  FILE* pipe = popen("/usr/sbin/ioreg -r -d 1 -w 0 -c IOAccelerator", "r");
  if (!pipe) return -1;
  char line[4096];
  int found = -1;
  while (std::fgets(line, sizeof line, pipe))
    if (const char* at = std::strstr(line, "\"Device Utilization %\"=")) found = std::atoi(at + 23);
  pclose(pipe);
  return found;
}
double Median(std::vector<double> values) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}
double Percentile(std::vector<double> values, double p) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  return values[std::min(values.size() - 1, size_t(p * (values.size() - 1) + 0.5))];
}
}  // namespace

@interface Bench : NSObject <NSApplicationDelegate, NSWindowDelegate, SCStreamOutput>
@end

@implementation Bench {
  std::map<std::string, std::string> _options;
  Connection* _connection;
  dispatch_queue_t _session;  // every session call runs here
  dispatch_queue_t _capture;
  NSWindow* _window;
  CALayer* _root;
  CALayerHost* _remote;
  CALayer* _frames;  // mach sink
  NSNumber* _page;
  BOOL _menus;  // attach with menus:true
  pid_t _engine;
  mach_port_t _port;
  IOSurfaceRef _held;
  std::atomic<int> _received;
  SCStream* _stream;
  // Latency (capture queue).
  BOOL _waiting;
  int _expect, _lastSeen, _target, _misses, _sequence;
  uint64_t _sent;
  std::vector<double> _latencies;
  uint64_t _uniqueFrames, _lastHash;
  // Pixels at the window's centre, for checks (capture queue).
  uint32_t _centre;
  SCWindow* _scWindow;
  NSString* _shot;
}

- (instancetype)initWithOptions:(std::map<std::string, std::string>)options {
  if ((self = [super init])) {
    _options = std::move(options);
    _session = dispatch_queue_create("session", DISPATCH_QUEUE_SERIAL);
    _capture = dispatch_queue_create("capture", DISPATCH_QUEUE_SERIAL);
    _lastSeen = -1;
  }
  return self;
}

- (std::string)option:(const char*)name or:(const char*)fallback {
  const auto found = _options.find(name);
  return found == _options.end() ? fallback : found->second;
}
- (BOOL)layer {
  return [self option:"sink" or:"layer"] == "layer";
}
- (NSString*)url:(const char*)page {
  return [NSString stringWithFormat:@"%s%s", [self option:"base" or:""].c_str(), page];
}

// Synchronous session call, for setup; input goes through -send:.
- (NSDictionary*)call:(NSString*)op params:(NSDictionary*)params {
  __block NSDictionary* reply;
  dispatch_sync(_session, ^{
    reply = self->_connection->Call(op, params);
  });
  return reply;
}
- (NSDictionary*)result:(NSString*)op params:(NSDictionary*)params {
  NSDictionary* reply = [self call:op params:params];
  if (![reply[@"ok"] boolValue])
    Fail([NSString stringWithFormat:@"%@ failed: %@", op, reply[@"error"]]);
  return reply[@"result"];
}

- (NSDictionary*)screenRect {
  const NSRect rect = [_window convertRectToScreen:_window.contentView.frame];
  return @{
    @"x" : @(rect.origin.x),
    @"y" : @(rect.origin.y),
    @"width" : @(rect.size.width),
    @"height" : @(rect.size.height)
  };
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
  const std::string directory = [self option:"session-dir" or:""], session = [self option:"session"
                                                                                       or:""];
  if (directory.empty() || session.empty() || [self option:"base" or:""].empty())
    Fail(@"--session, --session-dir and --base are required");
  _connection = new Connection(directory + "/" + session + ".sock");
  NSDictionary* hello =
      [self result:@"hello"
            params:@{@"protocols" : @[ @1 ], @"owner" : @"layer-bench", @"role" : @"host"}];
  _engine = pid_t([hello[@"engine"][@"pid"] intValue]);
  if (self.layer && ![hello[@"capabilities"] containsObject:@"view.remoteLayer"])
    Fail(@"the session has no view.remoteLayer");

  const double width = std::stod([self option:"width" or:"800"]),
               height = std::stod([self option:"height" or:"600"]);
  _window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect(std::stod([self option:"x" or:"200"]),
                                     std::stod([self option:"y" or:"200"]), width, height)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  _window.title = [NSString
      stringWithFormat:@"remote-layer-bench (%s)", [self option:"sink" or:"layer"].c_str()];
  _window.releasedWhenClosed = NO;
  _window.delegate = self;
  NSView* view = _window.contentView;
  view.wantsLayer = YES;
  _root = [CALayer layer];
  _root.backgroundColor = NSColor.systemPinkColor.CGColor;  // where nothing is drawn
  _root.geometryFlipped = YES;
  _root.frame = view.bounds;
  _root.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
  [view.layer addSublayer:_root];
  [_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];

  const std::string test = [self option:"test" or:"latency"];
  if (test == "tabs") {
    // Housekeeping between runs: list this session's tabs and close them.
    NSArray* tabs = [self result:@"tabs.list" params:@{}][@"tabs"];
    for (NSDictionary* tab in tabs) {
      Out(@{@"tab" : tab});
      [self call:@"tabs.close" params:@{@"page" : tab[@"page"]}];
    }
    [NSApp terminate:nil];
    return;
  }
  const char* page = test == "fps" ? "anim.html" : test == "checks" ? "checks.html" : "toggle.html";
  [self open:[self url:page]];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(),
                 ^{
                   if (test == "checks")
                     [self checks];
                   else
                     [self startCapture];
                 });
}

- (void)open:(NSString*)url {
  if (self.layer) {
    NSDictionary* tab = [self result:@"tabs.open"
                              params:@{@"url" : url, @"sink" : @"remote-layer"}];
    _page = tab[@"page"];
    NSDictionary* attached = [self result:@"view.attach"
                                   params:@{
                                     @"page" : _page,
                                     @"sink" : @"remote-layer",
                                     @"screenRect" : self.screenRect,
                                     @"scale" : @(_window.backingScaleFactor),
                                     @"menus" : @(_menus)
                                   }];
    Out(@{@"attached" : attached});
    _remote = [NSClassFromString(@"CALayerHost") layer];
    _remote.anchorPoint = CGPointZero;
    _remote.frame = _root.bounds;
    [_root addSublayer:_remote];
    _remote.contextId = uint32_t([attached[@"contextId"] unsignedLongLongValue]);
    ++_received;
    return;
  }
  NSDictionary* tab = [self result:@"tabs.open" params:@{@"url" : url}];
  _page = tab[@"page"];
  const std::string name = "com.suitecut.remote-layer-bench." + std::to_string(getpid());
  if (bootstrap_check_in(bootstrap_port, name.c_str(), &_port) != KERN_SUCCESS)
    Fail(@"cannot check in a port");
  _frames = [CALayer layer];
  _frames.anchorPoint = CGPointZero;
  _frames.contentsGravity = kCAGravityTopLeft;
  [_root addSublayer:_frames];
  [self receiveFrames];
  const NSSize size = _window.contentView.frame.size;
  [self result:@"view.resize"
        params:@{@"view" : _page, @"width" : @(int(size.width)), @"height" : @(int(size.height))}];
  NSDictionary* attached =
      [self result:@"view.attach"
            params:@{
              @"page" : _page,
              @"sink" : @{@"kind" : @"mach-bootstrap", @"name" : @(name.c_str())},
              @"scale" : @(_window.backingScaleFactor),
              @"fps" : @(std::stoi([self option:"fps" or:"120"])),
              @"format" : @"bgra"
            }];
  Out(@{@"attached" : attached});
}

- (void)receiveFrames {
  mach_port_t port = _port;
  __weak Bench* weak = self;
  [NSThread detachNewThreadWithBlock:^{
    struct {
      mach_msg_header_t header;
      mach_msg_body_t body;
      mach_msg_port_descriptor_t surface;
      uint32_t magic, width, height, reserved;
      uint64_t timestamp;
      mach_msg_audit_trailer_t trailer;
    } m;
    for (;;) {
      std::memset(&m, 0, sizeof m);
      if (mach_msg(&m.header, MACH_RCV_MSG, 0, sizeof m, port, MACH_MSG_TIMEOUT_NONE,
                   MACH_PORT_NULL) != MACH_MSG_SUCCESS)
        continue;
      IOSurfaceRef surface = IOSurfaceLookupFromMachPort(m.surface.name);
      mach_port_deallocate(mach_task_self(), m.surface.name);
      if (!surface) continue;
      IOSurfaceIncrementUseCount(surface);
      OnMain(^{
        [weak show:surface];
      });
    }
  }];
}

- (void)show:(IOSurfaceRef)surface {
  const CGFloat scale = _window.backingScaleFactor;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _frames.contents = (__bridge id)surface;
  _frames.contentsScale = scale;
  _frames.frame =
      CGRectMake(0, 0, IOSurfaceGetWidth(surface) / scale, IOSurfaceGetHeight(surface) / scale);
  [CATransaction commit];
  if (_held) {
    IOSurfaceDecrementUseCount(_held);
    CFRelease(_held);
  }
  _held = surface;
  ++_received;
}

// The host's duties: follow the window with the view.
- (void)place {
  if (!self.layer || !_page) return;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _remote.frame = _root.bounds;
  [CATransaction commit];
  NSDictionary* params = @{@"view" : _page, @"screenRect" : self.screenRect};
  dispatch_async(_session, ^{
    self->_connection->Call(@"view.place", params);
  });
}
- (void)windowDidMove:(NSNotification*)note {
  [self place];
}
- (void)windowDidResize:(NSNotification*)note {
  [self place];
}
- (void)windowDidChangeBackingProperties:(NSNotification*)note {
  [self place];
}
- (void)windowDidMiniaturize:(NSNotification*)note {
  if (self.layer) [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @NO}];
}
- (void)windowDidDeminiaturize:(NSNotification*)note {
  if (self.layer) [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @YES}];
}

// Input, timed from just before it is written.
- (void)send:(NSArray*)events {
  NSDictionary* params = @{@"view" : _page, @"events" : events};
  dispatch_async(_session, ^{
    self->_sent = mach_absolute_time();
    self->_connection->Call(@"input.batch", params);
  });
}

// ---- capture of this window only ----
- (void)startCapture {
  [SCShareableContent
      getShareableContentExcludingDesktopWindows:YES
                             onScreenWindowsOnly:YES
                               completionHandler:^(SCShareableContent* content, NSError* error) {
                                 SCWindow* mine = nil;
                                 for (SCWindow* w in content.windows)
                                   if (w.windowID == CGWindowID(self->_window.windowNumber))
                                     mine = w;
                                 if (!mine) Fail([NSString stringWithFormat:@"capture: %@", error]);
                                 self->_scWindow = mine;
                                 OnMain(^{
                                   [self capture:mine];
                                 });
                               }];
}

- (void)capture:(SCWindow*)window {
  SCContentFilter* filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
  SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
  const CGFloat scale = _window.backingScaleFactor;
  config.width = size_t(window.frame.size.width * scale);
  config.height = size_t(window.frame.size.height * scale);
  config.pixelFormat = kCVPixelFormatType_32BGRA;
  config.minimumFrameInterval = CMTimeMake(1, 240);
  config.queueDepth = 8;
  config.showsCursor = NO;
  _stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:nil];
  NSError* error = nil;
  [_stream addStreamOutput:self
                      type:SCStreamOutputTypeScreen
        sampleHandlerQueue:_capture
                     error:&error];
  [_stream startCaptureWithCompletionHandler:^(NSError* failed) {
    if (failed) Fail([NSString stringWithFormat:@"capture failed: %@", failed]);
    OnMain(^{
      [self begin];
    });
  }];
}

- (void)begin {
  const std::string test = [self option:"test" or:"latency"];
  if (test == "latency") {
    _target = std::stoi([self option:"count" or:"40"]);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(),
                   ^{
                     [self nextInput];
                   });
  } else if (test == "fps") {
    [self measureFps];
  }
}

- (void)nextInput {
  dispatch_async(_capture, ^{
    if (self->_lastSeen < 0) {
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC),
                     dispatch_get_main_queue(), ^{
                       [self nextInput];
                     });
      return;
    }
    self->_expect = 1 - self->_lastSeen;
    self->_waiting = YES;
    const int sequence = ++self->_sequence;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), self->_capture, ^{
      if (!self->_waiting || self->_sequence != sequence) return;
      self->_waiting = NO;
      if (++self->_misses >= 5) {
        Out(@{
          @"test" : @"latency",
          @"error" : @"input is not reaching the page",
          @"misses" : @(self->_misses)
        });
        std::exit(1);
      }
      OnMain(^{
        [self nextInput];
      });
    });
    const bool key = [self option:"input" or:"click"] == "key";
    NSArray* events =
        key ? @[
          @{@"op" : @"input.key", @"action" : @"down", @"key" : @"a"},
          @{@"op" : @"input.key", @"action" : @"up", @"key" : @"a"}
        ]
            : @[
                @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @400, @"y" : @300, @"button" : @"left"},
                @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @400, @"y" : @300, @"button" : @"left"}
              ];
    OnMain(^{
      [self send:events];
    });
  });
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type {
  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
  if (!attachments || !CFArrayGetCount(attachments)) return;
  NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(attachments, 0);
  if ([info[SCStreamFrameInfoStatus] integerValue] != SCFrameStatusComplete) return;
  const uint64_t displayed = [info[SCStreamFrameInfoDisplayTime] unsignedLongLongValue];
  CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
  if (!pixels) return;
  CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
  const size_t w = CVPixelBufferGetWidth(pixels), h = CVPixelBufferGetHeight(pixels);
  const uint8_t* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pixels));
  const size_t stride = CVPixelBufferGetBytesPerRow(pixels);
  const uint8_t* centre = base + (h * 6 / 10) * stride + (w / 2) * 4;
  _centre = uint32_t(centre[2]) << 16 | uint32_t(centre[1]) << 8 | centre[0];
  const int light = centre[2] > 128 && centre[1] > 128;
  uint64_t hash = 1469598103934665603ull;
  const uint8_t* row = base + (h / 2) * stride;
  for (size_t x = 0; x < w * 4; x += 4)
    hash = (hash ^ (row[x] | row[x + 1] << 8 | row[x + 2] << 16)) * 1099511628211ull;
  if (hash != _lastHash) ++_uniqueFrames;
  _lastHash = hash;
  if (_shot) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(
        const_cast<uint8_t*>(base), w, h, 8, stride, space,
        uint32_t(kCGImageAlphaPremultipliedFirst) | uint32_t(kCGBitmapByteOrder32Little));
    CGImageRef image = CGBitmapContextCreateImage(context);
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage:image];
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:_shot
                                                                            atomically:YES];
    CGImageRelease(image);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    _shot = nil;
  }
  CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
  _lastSeen = light;
  if (_waiting && light == _expect && displayed > _sent) {
    _waiting = NO;
    _latencies.push_back(MsFrom(displayed - _sent));
    if (int(_latencies.size()) >= _target) {
      Out(@{
        @"test" : @"latency",
        @"sink" : @([self option:"sink" or:"layer"].c_str()),
        @"input" : @([self option:"input" or:"click"].c_str()),
        @"n" : @(_latencies.size()),
        @"misses" : @(_misses),
        @"medianMs" : @(Median(_latencies)),
        @"p90Ms" : @(Percentile(_latencies, .9)),
        @"minMs" : @(Percentile(_latencies, 0)),
        @"maxMs" : @(Percentile(_latencies, 1))
      });
      OnMain(^{
        [self finish];
      });
      return;
    }
    const int64_t gap = 200 + arc4random_uniform(150);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, gap * NSEC_PER_MSEC), dispatch_get_main_queue(),
                   ^{
                     [self nextInput];
                   });
  }
}

- (NSString*)title {
  NSDictionary* tabs = [self result:@"tabs.list" params:@{}];
  for (NSDictionary* tab in tabs[@"tabs"])
    if ([tab[@"page"] isEqual:_page]) return tab[@"title"];
  return @"";
}

- (void)measureFps {
  const double seconds = std::stod([self option:"seconds" or:"10"]);
  std::vector<pid_t> engine;
  Tree(_engine, engine);
  const double before = CpuMs(engine);
  rusage own_before{};
  getrusage(RUSAGE_SELF, &own_before);
  dispatch_sync(_capture, ^{
    self->_uniqueFrames = 0;
  });
  const int start_received = _received;
  const uint64_t started = mach_absolute_time();
  std::vector<double> rates, gpu;
  std::atomic<bool> sampling{true};
  std::thread sampler([&] {
    while (sampling) {
      const int value = GpuPercent();
      if (value >= 0) gpu.push_back(value);
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  });
  for (int second = 0; second < int(seconds); ++second) {
    [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
    NSString* title = self.title;
    if ([title hasPrefix:@"raf "]) rates.push_back([[title substringFromIndex:4] doubleValue]);
  }
  sampling = false;
  sampler.join();
  const double elapsed = MsFrom(mach_absolute_time() - started) / 1000;
  const double after = CpuMs(engine);
  rusage own_after{};
  getrusage(RUSAGE_SELF, &own_after);
  auto ms = [](const timeval& t) { return t.tv_sec * 1000.0 + t.tv_usec / 1000.0; };
  const double own = ms(own_after.ru_utime) + ms(own_after.ru_stime) - ms(own_before.ru_utime) -
                     ms(own_before.ru_stime);
  __block uint64_t unique = 0;
  dispatch_sync(_capture, ^{
    unique = self->_uniqueFrames;
  });
  const double fps = Median(rates);
  Out(@{
    @"test" : @"fps",
    @"sink" : @([self option:"sink" or:"layer"].c_str()),
    @"seconds" : @(elapsed),
    @"pageRafPerSecond" : @(fps),
    @"capturedChangedFramesPerSecond" : @(unique / elapsed),
    @"hostFramesPerSecond" : self.layer ? [NSNull null] : @((_received - start_received) / elapsed),
    @"engineCpuPercent" : @((after - before) / elapsed / 10),
    @"engineCpuMsPerFrame" : fps > 0 ? @((after - before) / elapsed / fps) : [NSNull null],
    @"hostCpuPercent" : @(own / elapsed / 10),
    @"gpuPercentMedian" : @(Median(gpu)),
    @"engineProcesses" : @(engine.size())
  });
  [self finish];
}

// ---- checks of the windowed-mode issues (layer sink) ----
- (NSDictionary*)state {
  NSData* data = [self.title dataUsingEncoding:NSUTF8StringEncoding];
  NSDictionary* state =
      data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
  return [state isKindOfClass:NSDictionary.class] ? state : @{};
}
- (void)wait:(double)seconds {
  [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}
- (void)input:(NSArray*)events {
  NSDictionary* reply = [self call:@"input.batch" params:@{@"view" : _page, @"events" : events}];
  if (![reply[@"ok"] boolValue]) Out(@{@"inputFailed" : reply[@"error"] ?: @"?"});
}
- (void)check:(NSString*)name ok:(BOOL)ok detail:(id)detail {
  Out(@{@"check" : name, @"ok" : @(ok), @"detail" : detail ?: [NSNull null]});
}

// The engine's windows on screen, by CGWindowList: bounds and layer only.
- (NSArray*)engineWindows {
  NSMutableArray* found = [NSMutableArray array];
  NSArray* windows = CFBridgingRelease(
      CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
  std::vector<pid_t> engine;
  Tree(_engine, engine);
  for (NSDictionary* window in windows) {
    const pid_t owner = pid_t([window[(id)kCGWindowOwnerPID] intValue]);
    if (std::find(engine.begin(), engine.end(), owner) == engine.end()) continue;
    [found addObject:@{
      @"bounds" : window[(id)kCGWindowBounds],
      @"layer" : window[(id)kCGWindowLayer]
    }];
  }
  return found;
}

// The engine's open menu window (popup menu level), or nil.
- (NSDictionary*)menuWindow {
  for (NSDictionary* window in self.engineWindows)
    if ([window[@"layer"] intValue] == kCGPopUpMenuWindowLevel) return window[@"bounds"];
  return nil;
}
// Waits up to |seconds| for the menu window to be there (or gone): the
// time it took in ms, or -1.
- (double)waitMenu:(BOOL)open seconds:(double)seconds {
  const uint64_t start = mach_absolute_time();
  for (;;) {
    const double ms = MsFrom(mach_absolute_time() - start);
    if ((self.menuWindow != nil) == open) return ms;
    if (ms > seconds * 1000) return -1;
    [self wait:0.002];
  }
}
- (void)engineKey:(CGKeyCode)code {
  for (const bool down : {true, false}) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, code, down);
    CGEventPostToPid(_engine, event);
    CFRelease(event);
  }
}
- (NSArray*)rightClick:(int)x y:(int)y {
  return @[
    @{
      @"op" : @"input.pointer",
      @"action" : @"down",
      @"x" : @(x),
      @"y" : @(y),
      @"button" : @"right"
    },
    @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @(x), @"y" : @(y), @"button" : @"right"}
  ];
}

// A still of this window alone, now (SCStream sends frames only on
// change). Returns the centre pixel as 0xRRGGBB and saves a PNG if |name|.
- (uint32_t)still:(NSString*)name {
  SCContentFilter* filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:_scWindow];
  SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
  const CGFloat scale = _window.backingScaleFactor;
  config.width = size_t(_window.frame.size.width * scale);
  config.height = size_t(_window.frame.size.height * scale);
  config.showsCursor = NO;
  __block CGImageRef image = nullptr;
  __block BOOL done = NO;
  [SCScreenshotManager captureImageWithFilter:filter
                                configuration:config
                            completionHandler:^(CGImageRef captured, NSError*) {
                              if (captured) image = CGImageRetain(captured);
                              done = YES;
                            }];
  for (int i = 0; i < 200 && !done; ++i) [self wait:0.01];
  if (!image) return 0;
  const size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
  uint8_t pixel[4] = {};
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGContextRef context =
      CGBitmapContextCreate(pixel, 1, 1, 8, 4, space, uint32_t(kCGImageAlphaPremultipliedLast));
  // The pixel at (w/2, 60% down) lands on the 1x1 context's origin.
  CGContextDrawImage(context, CGRectMake(-double(w / 2), -double(h - h * 6 / 10), w, h), image);
  CGContextRelease(context);
  CGColorSpaceRelease(space);
  if (name.length) {
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage:image];
    NSString* path =
        [NSString stringWithFormat:@"%s/%@.png", [self option:"out" or:"/tmp"].c_str(), name];
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path
                                                                            atomically:YES];
  }
  CGImageRelease(image);
  return uint32_t(pixel[0]) << 16 | uint32_t(pixel[1]) << 8 | pixel[2];
}

- (void)checks {
  [self startCapture];
  [self wait:1.5];
  const uint32_t first = [self still:@"first"];
  [self check:@"first-frame"
           ok:(first >> 8 & 255) > 120 && (first >> 16 & 255) < 60
       detail:@[ @(first >> 16 & 255), @(first >> 8 & 255), @(first & 255) ]];
  // 1. Keys: native keyDown/keyUp reach the focused field.
  [self input:@[
    @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @100, @"y" : @35, @"button" : @"left"},
    @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @100, @"y" : @35, @"button" : @"left"}
  ]];
  NSMutableArray* keys = [NSMutableArray array];
  for (NSString* key in @[ @"h", @"i", @"Shift", @"A", @"Backspace", @"ArrowLeft", @"x" ]) {
    [keys addObject:@{@"op" : @"input.key", @"action" : @"down", @"key" : key}];
    if (![key isEqualToString:@"Shift"])
      [keys addObject:@{@"op" : @"input.key", @"action" : @"up", @"key" : key}];
    if ([key isEqualToString:@"A"])
      [keys addObject:@{@"op" : @"input.key", @"action" : @"up", @"key" : @"Shift"}];
  }
  [self input:keys];
  [self wait:0.5];
  NSDictionary* state = self.state;
  [self check:@"keys"
           ok:[state[@"value"] isEqual:@"hxi"] && [state[@"focus"] boolValue]
       detail:state];
  // 2. Typed text and IME composition through NSTextInputClient, at the
  //    caret, which the keys above left after the x.
  [self input:@[ @{@"op" : @"input.text", @"text" : @"!é"} ]];
  [self call:@"input.ime.set" params:@{@"view" : _page, @"text" : @"かな"}];
  [self wait:0.2];
  NSDictionary* composing = self.state;
  [self call:@"input.ime.commit" params:@{@"view" : _page, @"text" : @"仮名"}];
  [self wait:0.5];
  state = self.state;
  [self check:@"text-and-ime"
           ok:[state[@"value"] isEqual:@"hx!é仮名i"] && [composing[@"value"] isEqual:@"hx!éかなi"]
       detail:@{@"composing" : composing[@"value"] ?: @"", @"committed" : state[@"value"] ?: @""}];
  // 3. Wheel: a trackpad gesture with phases, then a mouse wheel's notches.
  NSMutableArray* wheel = [NSMutableArray array];
  [wheel addObject:@{
    @"op" : @"input.wheel",
    @"x" : @400,
    @"y" : @300,
    @"deltaX" : @0,
    @"deltaY" : @0,
    @"precise" : @YES,
    @"phase" : @"began"
  }];
  for (int i = 0; i < 10; ++i)
    [wheel addObject:@{
      @"op" : @"input.wheel",
      @"x" : @400,
      @"y" : @300,
      @"deltaX" : @0,
      @"deltaY" : @20.5,
      @"precise" : @YES,
      @"phase" : @"changed"
    }];
  [wheel addObject:@{
    @"op" : @"input.wheel",
    @"x" : @400,
    @"y" : @300,
    @"deltaX" : @0,
    @"deltaY" : @0,
    @"precise" : @YES,
    @"phase" : @"ended"
  }];
  [self input:wheel];
  [self wait:0.6];
  NSDictionary* precise = self.state;
  [self input:@[
    @{@"op" : @"input.wheel", @"x" : @400, @"y" : @300, @"deltaX" : @0, @"deltaY" : @120}
  ]];
  [self wait:1.0];
  state = self.state;
  [self check:@"wheel"
           ok:[precise[@"scrollY"] intValue] == 205 && [state[@"scrollY"] intValue] > 205
       detail:@{
         @"preciseScrollY" : precise[@"scrollY"] ?: @0,
         @"afterNotch" : state[@"scrollY"] ?: @0,
         @"wheelEvents" : state[@"wheels"] ?: @0
       }];
  [self input:@[ @{
          @"op" : @"input.wheel",
          @"x" : @400,
          @"y" : @300,
          @"deltaX" : @0,
          @"deltaY" : @-100000,
          @"precise" : @YES
        } ]];
  [self wait:0.5];
  // 4. A <select>'s native menu opens over the select in this window.
  const NSRect content = [_window convertRectToScreen:_window.contentView.frame];
  const CGFloat primary = NSScreen.screens.firstObject.frame.size.height;
  // The select's top left, in CG's top-left screen coordinates.
  const CGPoint select =
      CGPointMake(content.origin.x + 20, primary - (content.origin.y + content.size.height) + 80);
  uint64_t sent = mach_absolute_time();
  [self input:@[
    @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @60, @"y" : @92, @"button" : @"left"},
    @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @60, @"y" : @92, @"button" : @"left"}
  ]];
  [self waitMenu:YES seconds:2];
  const double selectMs = MsFrom(mach_absolute_time() - sent);
  // A person's keys come later than a script's: give the menu time to take them.
  [self wait:0.5];
  NSArray* windows = self.engineWindows;
  NSDictionary* menu = nil;
  for (NSDictionary* window in windows)
    if ([window[@"layer"] intValue] == kCGPopUpMenuWindowLevel) menu = window[@"bounds"];
  const double dx = menu ? [menu[@"X"] doubleValue] - select.x : 1e9;
  const double dy = menu ? [menu[@"Y"] doubleValue] - select.y : 1e9;
  [self check:@"select-menu-position"
           ok:menu && std::abs(dx) < 60 && std::abs(dy) < 120
       detail:@{
         @"menu" : menu ?: [NSNull null],
         @"select" : @[ @(select.x), @(select.y) ],
         @"shownAfterMs" : @(selectMs),
         @"engineWindows" : windows
       }];
  // Choose the second item the way a person's keys would: the menu is the
  // engine's, so its keys go to the engine process.
  for (const CGKeyCode code : {CGKeyCode(125), CGKeyCode(36)}) {
    for (const bool down : {true, false}) {
      CGEventRef event = CGEventCreateKeyboardEvent(nullptr, code, down);
      CGEventPostToPid(_engine, event);
      CFRelease(event);
    }
    [self wait:0.3];
  }
  [self wait:0.5];
  state = self.state;
  NSArray* after = self.engineWindows;
  BOOL closed = YES;
  for (NSDictionary* window in after)
    if ([window[@"layer"] intValue] == kCGPopUpMenuWindowLevel) closed = NO;
  [self check:@"select-menu-choose"
           ok:closed && [state[@"select"] isEqual:@"two"]
       detail:@{@"select" : state[@"select"] ?: @"", @"menuClosed" : @(closed)}];
  // 4b. A right click with no host menus: Chromium's own context menu opens
  //     at the pointer, over this window; Escape closes it.
  const CGPoint pointer =
      CGPointMake(content.origin.x + 100, primary - (content.origin.y + content.size.height) + 35);
  std::vector<double> contextMs;
  NSDictionary* context = nil;
  NSMutableArray* sentAt = [NSMutableArray array];
  for (int i = 0; i < 5; ++i) {
    sent = mach_absolute_time();
    [sentAt addObject:@(NSProcessInfo.processInfo.systemUptime)];
    [self input:[self rightClick:100 y:35]];
    if ([self waitMenu:YES seconds:2] < 0) break;
    contextMs.push_back(MsFrom(mach_absolute_time() - sent));
    context = self.menuWindow;
    [self engineKey:53];  // Escape
    if ([self waitMenu:NO seconds:2] < 0) break;
    [self wait:0.2];
  }
  const double cx = context ? [context[@"X"] doubleValue] - pointer.x : 1e9;
  const double cy = context ? [context[@"Y"] doubleValue] - pointer.y : 1e9;
  [self check:@"context-menu-native"
           ok:contextMs.size() == 5 && std::abs(cx) < 30 && std::abs(cy) < 30 && !self.menuWindow
       detail:@{
         @"menu" : context ?: [NSNull null],
         @"pointer" : @[ @(pointer.x), @(pointer.y) ],
         @"shownAfterMsMedian" : @(Median(contextMs)),
         @"shownAfterMsMax" : @(contextMs.empty() ? 0 : Percentile(contextMs, 1)),
         @"opened" : @(contextMs.size()),
         @"sentAt" : sentAt
       }];
  // 4c. Choosing from it runs the item: Select All in the field.
  [self input:[self rightClick:100 y:35]];
  [self waitMenu:YES seconds:2];
  [self wait:0.5];
  for (const CGKeyCode code : {CGKeyCode(126), CGKeyCode(36)}) {  // up to the last item, Return
    [self engineKey:code];
    [self wait:0.15];
  }
  [self waitMenu:NO seconds:2];
  [self wait:0.3];
  state = self.state;
  [self check:@"context-menu-choose"
           ok:[state[@"selection"] isEqual:@[ @0, @([state[@"value"] length]) ]]
       detail:@{
         @"selection" : state[@"selection"] ?: [NSNull null],
         @"value" : state[@"value"] ?: @""
       }];
  // 4d. A menu open when the app hides the view closes with it.
  [self input:[self rightClick:100 y:35]];
  const BOOL openBeforeHide = [self waitMenu:YES seconds:2] >= 0;
  [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @NO}];
  const double closedAfter = [self waitMenu:NO seconds:1];
  [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @YES}];
  [self wait:0.3];
  [self check:@"menu-closes-when-hidden"
           ok:openBeforeHide && closedAfter >= 0
       detail:@{@"opened" : @(openBeforeHide), @"closedAfterMs" : @(closedAfter)}];
  // 5. Move the window, then navigate cross-site: the page must still show.
  NSRect frame = _window.frame;
  frame.origin.x += 120;
  frame.origin.y -= 60;
  [_window setFrame:frame display:YES];
  [self wait:0.5];
  NSString* other =
      [NSString stringWithFormat:@"%s%s", [self option:"other" or:""].c_str(), "checks.html"];
  [self result:@"tabs.navigate" params:@{@"page" : _page, @"url" : other}];
  [self wait:2.0];
  state = self.state;
  uint32_t centre = [self still:@"cross-site"];
  // checks.html is green (#0a0); the host's own background is pink.
  const int r = centre >> 16 & 255, g = centre >> 8 & 255, b = centre & 255;
  [self check:@"cross-site-after-move"
           ok:[state[@"host"] length] && g > 120 && r < 60 && b < 60
       detail:@{
         @"host" : state[@"host"] ?: @"",
         @"centre" : @[ @(r), @(g), @(b) ],
         @"dpr" : state[@"dpr"] ?: @0,
         @"size" : @[ state[@"w"] ?: @0, state[@"h"] ?: @0 ]
       }];
  // 6. Keys still reach the new renderer.
  [self input:@[
    @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @100, @"y" : @35, @"button" : @"left"},
    @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @100, @"y" : @35, @"button" : @"left"},
    @{@"op" : @"input.key", @"action" : @"down", @"key" : @"z"},
    @{@"op" : @"input.key", @"action" : @"up", @"key" : @"z"}
  ]];
  [self wait:0.5];
  state = self.state;
  [self check:@"keys-after-cross-site" ok:[state[@"value"] isEqual:@"z"] detail:state];
  // 6b. view.screenshot of a windowed page comes from DevTools, as before.
  NSDictionary* shot = [self result:@"view.screenshot" params:@{@"page" : _page}];
  NSData* png = [[NSData alloc] initWithBase64EncodedString:shot[@"base64"] ?: @"" options:0];
  NSBitmapImageRep* rep = png ? [NSBitmapImageRep imageRepWithData:png] : nil;
  NSColor* colour = [rep colorAtX:rep.pixelsWide / 2 y:rep.pixelsHigh * 6 / 10];
  colour = [colour colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
  [self check:@"screenshot"
           ok:colour && colour.greenComponent > 0.5 && colour.redComponent < 0.25
       detail:@{
         @"size" : @[ @(rep.pixelsWide), @(rep.pixelsHigh) ],
         @"centre" : @[ @(colour.redComponent), @(colour.greenComponent), @(colour.blueComponent) ]
       }];
  // 7. Hidden and detached: the layer goes blank.
  [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @NO}];
  [self wait:0.6];
  centre = [self still:@"hidden"];
  const BOOL blankHidden = (centre >> 8 & 255) < 120;
  [self call:@"view.visible" params:@{@"view" : _page, @"visible" : @YES}];
  [self wait:0.8];
  centre = [self still:@"shown-again"];
  const BOOL shownAgain = (centre >> 8 & 255) > 120;
  [self call:@"view.detach" params:@{@"view" : _page}];
  [self wait:0.6];
  centre = [self still:@"detached"];
  const BOOL blankDetached = (centre >> 8 & 255) < 120;
  [self check:@"visible-and-detach"
           ok:blankHidden && shownAgain && blankDetached
       detail:@{
         @"blankWhileHidden" : @(blankHidden),
         @"shownAgain" : @(shownAgain),
         @"blankAfterDetach" : @(blankDetached)
       }];
  // 8. Close a tab while its context menu, then its <select>'s, is open:
  //    the menu goes and the engine lives on.
  for (NSString* which in @[ @"context", @"select" ]) {
    if (_page) [self call:@"tabs.close" params:@{@"page" : _page}];
    _page = nil;
    [self open:[self url:"checks.html"]];
    [self wait:1.5];
    if ([which isEqual:@"context"])
      [self input:[self rightClick:100 y:35]];
    else
      [self input:@[
        @{
          @"op" : @"input.pointer",
          @"action" : @"down",
          @"x" : @60,
          @"y" : @92,
          @"button" : @"left"
        },
        @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @60, @"y" : @92, @"button" : @"left"}
      ]];
    const BOOL opened = [self waitMenu:YES seconds:2] >= 0;
    const uint64_t began = mach_absolute_time();
    NSDictionary* closed = [self call:@"tabs.close" params:@{@"page" : _page}];
    const double closeMs = MsFrom(mach_absolute_time() - began);
    _page = nil;
    const double gone = [self waitMenu:NO seconds:2];
    [self wait:1.0];
    const BOOL alive = kill(_engine, 0) == 0 && [[self call:@"tabs.list"
                                                     params:@{}][@"ok"] boolValue];
    [self check:[NSString stringWithFormat:@"close-with-%@-menu-open", which]
             ok:opened && [closed[@"ok"] boolValue] && gone >= 0 && alive
         detail:@{
           @"opened" : @(opened),
           @"closed" : closed[@"ok"] ?: @NO,
           @"closeMs" : @(closeMs),
           @"menuGone" : @(gone >= 0),
           @"engineAlive" : @(alive)
         }];
    if (!alive) break;
  }
  // 9. With menus:true a <select>'s native menu never shows (the host gets
  //    it as a view.menu event); a select in a cross-origin frame, which the
  //    engine can't read, gets its native menu.
  if (_page) [self call:@"tabs.close" params:@{@"page" : _page}];
  _page = nil;
  _menus = YES;
  [self open:[self url:"xo.html"]];
  [self wait:2.0];
  std::vector<double> flashes;
  for (int i = 0; i < 3; ++i) {
    [self input:@[
      @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @60, @"y" : @90, @"button" : @"left"},
      @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @60, @"y" : @90, @"button" : @"left"}
    ]];
    flashes.push_back([self waitMenu:YES seconds:0.4]);
    [self wait:0.2];
  }
  const BOOL neverShown =
      std::all_of(flashes.begin(), flashes.end(), [](double ms) { return ms < 0; });
  [self check:@"host-select-no-native-menu"
           ok:neverShown
       detail:@{@"appearedAfterMs" : @[ @(flashes[0]), @(flashes[1]), @(flashes[2]) ]}];
  [self input:@[
    @{@"op" : @"input.pointer", @"action" : @"down", @"x" : @60, @"y" : @170, @"button" : @"left"},
    @{@"op" : @"input.pointer", @"action" : @"up", @"x" : @60, @"y" : @170, @"button" : @"left"}
  ]];
  const double crossShown = [self waitMenu:YES seconds:1.5];
  [self wait:0.5];
  for (const CGKeyCode code : {CGKeyCode(125), CGKeyCode(36)}) {
    [self engineKey:code];
    [self wait:0.3];
  }
  [self wait:0.4];
  state = self.state;
  [self check:@"cross-origin-select-native-menu"
           ok:crossShown >= 0 && [state[@"inner"] isEqual:@"green"] && !self.menuWindow
       detail:@{@"shownAfterMs" : @(crossShown), @"inner" : state[@"inner"] ?: @""}];
  // 10. Without host menus, an agent's click on a <select> and its right
  //     click open no native menu: one would take the person's pointer and
  //     keyboard. (A person's do, checked above.)
  [self call:@"tabs.close" params:@{@"page" : _page}];
  _page = nil;
  _menus = NO;
  [self open:[self url:"checks.html"]];
  [self wait:2.0];
  NSMutableArray* agentMenus = [NSMutableArray array];
  for (NSDictionary* act in @[
         @{@"action" : @"mouse", @"event" : @"click", @"x" : @40, @"y" : @90},
         @{@"action" : @"mouse", @"event" : @"click", @"x" : @300, @"y" : @15, @"button" : @"right"}
       ]) {
    NSMutableDictionary* arguments = [act mutableCopy];
    arguments[@"response"] = @"none";
    [self call:@"agent.call" params:@{@"page" : _page, @"tool" : @"act", @"arguments" : arguments}];
    [agentMenus addObject:@([self waitMenu:YES seconds:0.6])];
    if (self.menuWindow) [self engineKey:53];  // Escape
    [self wait:0.2];
  }
  [self check:@"agent-input-no-native-menu"
           ok:[agentMenus[0] doubleValue] < 0 && [agentMenus[1] doubleValue] < 0
       detail:@{@"appearedAfterMs" : agentMenus}];
  // 11. Hiding, then closing, another layer tab leaves this tab's native
  //     menu open: only a page's own menu closes with it.
  NSDictionary* otherTab =
      [self result:@"tabs.open"
            params:@{@"url" : [self url:"checks.html"], @"sink" : @"remote-layer"}];
  [self result:@"view.attach"
        params:@{
          @"page" : otherTab[@"page"],
          @"sink" : @"remote-layer",
          @"screenRect" : self.screenRect
        }];
  [self wait:1.0];
  [self input:[self rightClick:300 y:15]];
  const double ownShown = [self waitMenu:YES seconds:1.5];
  [self result:@"view.visible" params:@{@"view" : otherTab[@"page"], @"visible" : @NO}];
  [self wait:0.3];
  const BOOL afterHide = self.menuWindow != nil;
  [self call:@"tabs.close" params:@{@"page" : otherTab[@"page"]}];
  [self wait:0.5];
  const BOOL afterClose = self.menuWindow != nil;
  if (self.menuWindow) [self engineKey:53];
  [self wait:0.3];
  [self check:@"other-tab-leaves-menu-open"
           ok:ownShown >= 0 && afterHide && afterClose
       detail:@{
         @"shownAfterMs" : @(ownShown),
         @"openAfterOtherHidden" : @(afterHide),
         @"openAfterOtherClosed" : @(afterClose)
       }];
  // 12. With menus:true, an agent's click on a select in a cross-origin
  //     frame opens no native menu either (a person's does, check 9).
  [self call:@"tabs.close" params:@{@"page" : _page}];
  _page = nil;
  _menus = YES;
  [self open:[self url:"xo.html"]];
  [self wait:2.0];
  [self call:@"agent.call"
      params:@{
        @"page" : _page,
        @"tool" : @"act",
        @"arguments" : @{
          @"action" : @"mouse",
          @"event" : @"click",
          @"x" : @60,
          @"y" : @170,
          @"response" : @"none"
        }
      }];
  const double agentCross = [self waitMenu:YES seconds:0.8];
  if (self.menuWindow) [self engineKey:53];
  [self check:@"agent-cross-origin-select-no-native-menu"
           ok:agentCross < 0
       detail:@{@"appearedAfterMs" : @(agentCross)}];
  [self finish];
}

- (void)finish {
  [_stream stopCaptureWithCompletionHandler:nil];
  if (_page) [self call:@"tabs.close" params:@{@"page" : _page}];
  [NSApp terminate:nil];
}
@end

int main(int argc, char** argv) {
  @autoreleasepool {
    std::map<std::string, std::string> options;
    for (int i = 1; i + 1 < argc; i += 2) {
      std::string key = argv[i];
      if (!key.starts_with("--")) Fail([NSString stringWithFormat:@"unexpected %s", argv[i]]);
      options[key.substr(2)] = argv[i + 1];
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    Bench* bench = [[Bench alloc] initWithOptions:options];
    NSApp.delegate = bench;
    [NSApp run];
  }
  return 0;
}
