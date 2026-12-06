// SPDX-License-Identifier: MIT
// Remote-layer spike, host side (throwaway, 2026-12-06). A window that shows
// the probe's page either with a CALayerHost (remote modes) or by receiving
// NV12 IOSurfaces on a Mach port it checked in, as the embed kit does
// (osr-mach). It launches the probe, forwards commands, and measures what a
// person sees by capturing its own window with ScreenCaptureKit:
//
//   latency   N clicks (or keys); each time from writing the input to the
//             engine to the first presented frame whose centre flipped colour
//   fps       presented frames per second while the page animates
//   idle      nothing; for CPU sampling from outside
//
// usage: host --engine=BIN --mode=M --test=T [--count=N] [--seconds=S]
//             [--input=click|key] [--x=X --y=Y] -- probe args...
// Commands on stdin go to the probe, except:
//   host-resize W H | host-move X Y | host-shot PATH | host-mini | host-unmini
//   host-cover | host-uncover | host-hide-layer | host-quit
#import <Cocoa/Cocoa.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>

@interface CALayerHost : CALayer
@property uint32_t contextId;
@end

static double MsFromTicks(uint64_t ticks) {
  static mach_timebase_info_data_t tb;
  if (!tb.denom) mach_timebase_info(&tb);
  return (double)ticks * tb.numer / tb.denom / 1e6;
}
static void Out(NSString* format, ...) {
  va_list args;
  va_start(args, format);
  NSString* s = [[NSString alloc] initWithFormat:format arguments:args];
  va_end(args);
  fprintf(stdout, "%s\n", s.UTF8String);
  fflush(stdout);
}

@interface Host : NSObject <NSApplicationDelegate, SCStreamOutput, SCStreamDelegate>
@end

@implementation Host {
  NSDictionary<NSString*, NSString*>* _opts;
  NSArray<NSString*>* _probeArgs;
  NSWindow* _window;
  NSWindow* _cover;
  CALayer* _root;
  CALayer* _frameLayer;   // osr-mach
  CALayerHost* _remote;   // remote modes
  NSTask* _task;
  NSFileHandle* _toProbe;
  mach_port_t _port;
  NSString* _portName;
  SCStream* _stream;
  dispatch_queue_t _captureQueue;
  // measurement state (capture queue)
  BOOL _waiting;
  int _expect;      // brightness expected after the input: 0 dark, 1 light
  int _lastSeen;
  uint64_t _t0;
  NSMutableArray<NSNumber*>* _latencies;
  int _target, _seq, _misses;
  uint64_t _completeFrames, _uniqueFrames, _lastHash;
  uint64_t _firstContent;
  NSString* _shotPath;
  int _received;
}

- (instancetype)initWithOptions:(NSDictionary*)opts probeArgs:(NSArray*)args {
  if ((self = [super init])) {
    _opts = opts;
    _probeArgs = args;
    _latencies = [NSMutableArray array];
    _captureQueue = dispatch_queue_create("capture", DISPATCH_QUEUE_SERIAL);
    _lastSeen = -1;
  }
  return self;
}
- (NSString*)opt:(NSString*)key or:(NSString*)fallback {
  return _opts[key] ?: fallback;
}
- (NSString*)mode {
  return [self opt:@"mode" or:@"windowed"];
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
  const int w = [[self opt:@"width" or:@"800"] intValue], h = [[self opt:@"height" or:@"600"] intValue];
  _window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect([[self opt:@"wx" or:@"80"] intValue],
                                     [[self opt:@"wy" or:@"120"] intValue], w, h)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  _window.title = [NSString stringWithFormat:@"remote-layer host (%@)", self.mode];
  _window.releasedWhenClosed = NO;
  NSView* view = _window.contentView;
  view.wantsLayer = YES;
  _root = [CALayer layer];
  _root.backgroundColor = NSColor.systemPinkColor.CGColor;  // shows where nothing is drawn
  _root.geometryFlipped = YES;
  _root.frame = view.bounds;
  _root.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
  [view.layer addSublayer:_root];
  [_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(windowResized:)
                                               name:NSWindowDidResizeNotification
                                             object:_window];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(scaleChanged:)
                                               name:NSWindowDidChangeBackingPropertiesNotification
                                             object:_window];
  if ([self.mode isEqualToString:@"osr-mach"]) [self checkInPort];
  if ([self.mode isEqualToString:@"self"]) {  // capture calibration: no engine
    _frameLayer = [CALayer layer];
    _frameLayer.frame = _root.bounds;
    [_root addSublayer:_frameLayer];
    CADisplayLink* link = [_window.contentView displayLinkWithTarget:self selector:@selector(tick:)];
    [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    [self contentArrived];
    [self readStdin];
    return;
  }
  if ([self.mode isEqualToString:@"attach"]) {  // an unrelated process told only the id
    Out(@"pids host=%d", getpid());
    [self showContext:(uint32_t)[_opts[@"context"] longLongValue]];
    [self readStdin];
    return;
  }
  [self launchProbe];
  [self readStdin];
}

// ---- today's path: the embed kit's receiver, minus the audit check ----
- (void)checkInPort {
  _portName = [NSString stringWithFormat:@"com.suitecut.spike.%d.%08x", getpid(), arc4random()];
  if (bootstrap_check_in(bootstrap_port, _portName.UTF8String, &_port) != KERN_SUCCESS) {
    Out(@"log check-in failed");
    exit(1);
  }
  _frameLayer = [CALayer layer];
  _frameLayer.anchorPoint = CGPointZero;
  _frameLayer.contentsGravity = kCAGravityTopLeft;
  [_root addSublayer:_frameLayer];
  mach_port_t port = _port;
  __weak Host* weakSelf = self;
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
      memset(&m, 0, sizeof m);
      if (mach_msg(&m.header, MACH_RCV_MSG, 0, sizeof m, port, MACH_MSG_TIMEOUT_NONE,
                   MACH_PORT_NULL) != MACH_MSG_SUCCESS)
        continue;
      IOSurfaceRef surface = IOSurfaceLookupFromMachPort(m.surface.name);
      mach_port_deallocate(mach_task_self(), m.surface.name);
      if (!surface) continue;
      IOSurfaceIncrementUseCount(surface);
      dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf showSurface:surface];
      });
    }
  }];
}

- (void)showSurface:(IOSurfaceRef)surface {
  static IOSurfaceRef previous = NULL;
  const CGFloat scale = _window.backingScaleFactor;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _frameLayer.contents = (__bridge id)surface;
  _frameLayer.contentsScale = scale;
  _frameLayer.frame = CGRectMake(0, 0, IOSurfaceGetWidth(surface) / scale,
                                 IOSurfaceGetHeight(surface) / scale);
  [CATransaction commit];
  if (previous) {
    IOSurfaceDecrementUseCount(previous);
    CFRelease(previous);
  }
  previous = surface;
  if (!_received++) [self contentArrived];
}

- (void)tick:(CADisplayLink*)link {
  static int n = 0;
  ++n;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _frameLayer.backgroundColor = CGColorCreateSRGB((n % 7) / 7.0, (n % 11) / 11.0, (n % 13) / 13.0, 1);
  [CATransaction commit];
}

- (void)showContext:(uint32_t)contextId {
  if (!_remote) {
    _remote = [NSClassFromString(@"CALayerHost") layer];
    _remote.anchorPoint = CGPointZero;
    [_root addSublayer:_remote];
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _remote.contextId = contextId;
  _remote.frame = _root.bounds;
  [CATransaction commit];
  Out(@"log hosting context %u", contextId);
  if (!_received++) [self contentArrived];
}

- (void)launchProbe {
  _task = [[NSTask alloc] init];
  _task.executableURL = [NSURL fileURLWithPath:_opts[@"engine"]];
  NSMutableArray* args = [NSMutableArray arrayWithArray:_probeArgs];
  [args addObject:[@"--mode=" stringByAppendingString:self.mode]];
  if (_portName) [args addObject:[@"--port=" stringByAppendingString:_portName]];
  [args addObject:[NSString stringWithFormat:@"--scale=%g", _window.backingScaleFactor]];
  _task.arguments = args;
  NSPipe* in = [NSPipe pipe];
  NSPipe* out = [NSPipe pipe];
  _task.standardInput = in;
  _task.standardOutput = out;
  _toProbe = in.fileHandleForWriting;
  __block NSMutableString* pending = [NSMutableString string];
  __weak Host* weakSelf = self;
  out.fileHandleForReading.readabilityHandler = ^(NSFileHandle* h) {
    NSData* d = h.availableData;
    if (!d.length) {
      h.readabilityHandler = nil;
      return;
    }
    [pending appendString:[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]];
    NSRange r;
    while ((r = [pending rangeOfString:@"\n"]).location != NSNotFound) {
      NSString* line = [pending substringToIndex:r.location];
      [pending deleteCharactersInRange:NSMakeRange(0, r.location + 1)];
      dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf probeSaid:line];
      });
    }
  };
  _task.terminationHandler = ^(NSTask* t) {
    Out(@"log probe exited %d", t.terminationStatus);
    dispatch_async(dispatch_get_main_queue(), ^{
      [NSApp terminate:nil];
    });
  };
  NSError* error = nil;
  if (![_task launchAndReturnError:&error]) {
    Out(@"log launch failed %@", error);
    exit(1);
  }
  Out(@"pids host=%d probe=%d", getpid(), _task.processIdentifier);
}

- (void)probeSaid:(NSString*)line {
  if ([line hasPrefix:@"context "]) {
    NSArray* parts = [line componentsSeparatedByString:@" "];
    uint32_t contextId = (uint32_t)[parts[1] longLongValue];
    if (contextId) [self showContext:contextId];
  }
  Out(@"probe: %@", line);
}

- (void)send:(NSString*)command {
  if (!_task) return;
  [_toProbe writeData:[[command stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding]];
}

- (void)windowResized:(NSNotification*)note {
  NSSize s = _window.contentView.bounds.size;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _remote.frame = _root.bounds;
  [CATransaction commit];
  [self send:[NSString stringWithFormat:@"resize %d %d", (int)s.width, (int)s.height]];
  [self updateCaptureSize];
}
- (void)updateCaptureSize {
  if (!_stream) return;
  SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
  const CGFloat scale = _window.backingScaleFactor;
  config.width = (size_t)(_window.frame.size.width * scale);
  config.height = (size_t)(_window.frame.size.height * scale);
  config.pixelFormat = kCVPixelFormatType_32BGRA;
  config.minimumFrameInterval = CMTimeMake(1, 240);
  config.queueDepth = 8;
  config.showsCursor = NO;
  [_stream updateConfiguration:config completionHandler:nil];
}
- (void)scaleChanged:(NSNotification*)note {
  Out(@"log host backing scale now %g on %@", _window.backingScaleFactor,
      _window.screen.localizedName);
  [self send:[NSString stringWithFormat:@"scale %g", _window.backingScaleFactor]];
  [self updateCaptureSize];
}

- (void)readStdin {
  __block NSMutableString* pending = [NSMutableString string];
  __weak Host* weakSelf = self;
  [NSFileHandle fileHandleWithStandardInput].readabilityHandler = ^(NSFileHandle* h) {
    NSData* d = h.availableData;
    if (!d.length) {
      h.readabilityHandler = nil;
      return;
    }
    [pending appendString:[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]];
    NSRange r;
    while ((r = [pending rangeOfString:@"\n"]).location != NSNotFound) {
      NSString* line = [pending substringToIndex:r.location];
      [pending deleteCharactersInRange:NSMakeRange(0, r.location + 1)];
      dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf command:line];
      });
    }
  };
}

- (void)command:(NSString*)line {
  NSArray<NSString*>* p = [line componentsSeparatedByString:@" "];
  if ([p[0] isEqualToString:@"host-resize"]) {
    NSRect f = _window.frame;
    NSRect c = [_window frameRectForContentRect:NSMakeRect(f.origin.x, f.origin.y, p[1].intValue,
                                                           p[2].intValue)];
    [_window setFrame:c display:YES];
  } else if ([p[0] isEqualToString:@"host-move"]) {
    [_window setFrameOrigin:NSMakePoint(p[1].intValue, p[2].intValue)];
  } else if ([p[0] isEqualToString:@"host-shot"]) {
    _shotPath = p[1];
  } else if ([p[0] isEqualToString:@"host-mini"]) {
    [_window miniaturize:nil];
  } else if ([p[0] isEqualToString:@"host-unmini"]) {
    [_window deminiaturize:nil];
  } else if ([p[0] isEqualToString:@"host-cover"]) {
    _cover = [[NSWindow alloc] initWithContentRect:NSInsetRect(_window.frame, -40, -40)
                                         styleMask:NSWindowStyleMaskBorderless
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    _cover.backgroundColor = NSColor.grayColor;
    _cover.releasedWhenClosed = NO;
    [_cover orderFront:nil];
  } else if ([p[0] isEqualToString:@"host-uncover"]) {
    [_cover orderOut:nil];
    _cover = nil;
  } else if ([p[0] isEqualToString:@"host-render"]) {
    // Can a process that hosts a context read its pixels without screen capture?
    const size_t w = (size_t)_root.bounds.size.width, h = (size_t)_root.bounds.size.height;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    [_root renderInContext:ctx];
    const uint8_t* px = CGBitmapContextGetData(ctx);
    size_t nonPink = 0;
    for (size_t i = 0; i < w * h; ++i) {
      const uint8_t* q = px + i * 4;
      if (!(q[0] > 200 && q[1] < 120 && q[2] > 60)) ++nonPink;  // the root's own pink
    }
    Out(@"result render-in-context: %zu of %zu pixels not the host's own background", nonPink, w * h);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
  } else if ([p[0] isEqualToString:@"host-quit"]) {
    [self finish];
  } else if ([p[0] isEqualToString:@"host-screens"]) {
    for (NSScreen* s in NSScreen.screens)
      Out(@"log screen %@ frame=%@ scale=%g", s.localizedName, NSStringFromRect(s.frame),
          s.backingScaleFactor);
  } else {
    [self send:line];
  }
}

// ---- capture ----
- (void)contentArrived {
  _firstContent = mach_absolute_time();
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    [self startCapture];
  });
}

- (void)startCapture {
  NSString* test = [self opt:@"test" or:@"none"];
  if ([test isEqualToString:@"idle"] || [test isEqualToString:@"none"]) {
    if ([test isEqualToString:@"idle"]) Out(@"ready");
    return;
  }
  [SCShareableContent
      getShareableContentExcludingDesktopWindows:NO
                             onScreenWindowsOnly:YES
                               completionHandler:^(SCShareableContent* content, NSError* error) {
                                 SCWindow* mine = nil;
                                 for (SCWindow* w in content.windows)
                                   if (w.windowID == (CGWindowID)self->_window.windowNumber) mine = w;
                                 if (!mine) {
                                   Out(@"log capture: window not found %@", error);
                                   return;
                                 }
                                 dispatch_async(dispatch_get_main_queue(), ^{
                                   [self captureWindow:mine];
                                 });
                               }];
}

- (void)captureWindow:(SCWindow*)window {
  SCContentFilter* filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
  SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
  const CGFloat scale = _window.backingScaleFactor;
  config.width = (size_t)(window.frame.size.width * scale);
  config.height = (size_t)(window.frame.size.height * scale);
  config.pixelFormat = kCVPixelFormatType_32BGRA;
  config.minimumFrameInterval = CMTimeMake(1, 240);
  config.queueDepth = 8;
  config.showsCursor = NO;
  _stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:self];
  NSError* error = nil;
  [_stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:_captureQueue error:&error];
  [_stream startCaptureWithCompletionHandler:^(NSError* e) {
    if (e) {
      Out(@"log capture failed %@", e);
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [self beginTest];
    });
  }];
}

- (void)beginTest {
  NSString* test = [self opt:@"test" or:@"none"];
  Out(@"log capture running, test %@", test);
  if ([test isEqualToString:@"latency"]) {
    [self send:@"focus"];
    _target = [[self opt:@"count" or:@"30"] intValue];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      [self nextInput];
    });
  } else if ([test isEqualToString:@"fps"]) {
    const int seconds = [[self opt:@"seconds" or:@"5"] intValue];
    dispatch_async(_captureQueue, ^{
      self->_completeFrames = 0;
      self->_uniqueFrames = 0;
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)seconds * NSEC_PER_SEC), _captureQueue, ^{
      Out(@"result fps=%.1f (changed pixels) complete=%.1f seconds=%d",
          (double)self->_uniqueFrames / seconds, (double)self->_completeFrames / seconds, seconds);
      dispatch_async(dispatch_get_main_queue(), ^{
        [self finish];
      });
    });
  } else {
    Out(@"ready");
  }
}

- (void)nextInput {
  dispatch_async(_captureQueue, ^{
    if (self->_lastSeen < 0) {  // no frame yet
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        [self nextInput];
      });
      return;
    }
    self->_expect = 1 - self->_lastSeen;
    self->_waiting = YES;
    const int seq = ++self->_seq;
    // A sample that shows nothing within 1.5 s is a miss; resynchronise.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), self->_captureQueue, ^{
      if (!self->_waiting || self->_seq != seq) return;
      self->_waiting = NO;
      if (++self->_misses >= 5) {
        Out(@"result latency misses=%d (input not reaching the page)", self->_misses);
        dispatch_async(dispatch_get_main_queue(), ^{
          [self finish];
        });
        return;
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        [self nextInput];
      });
    });
    NSString* input = [self opt:@"input" or:@"click"];
    NSString* command = [input isEqualToString:@"key"]
                            ? @"key a"
                            : [NSString stringWithFormat:@"click %@ %@", [self opt:@"x" or:@"400"],
                                                         [self opt:@"y" or:@"300"]];
    dispatch_async(dispatch_get_main_queue(), ^{
      self->_t0 = mach_absolute_time();
      [self send:command];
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
  ++_completeFrames;
  const uint64_t displayed = [info[SCStreamFrameInfoDisplayTime] unsignedLongLongValue];
  CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
  if (!pixels) return;
  CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
  const size_t w = CVPixelBufferGetWidth(pixels), h = CVPixelBufferGetHeight(pixels);
  const uint8_t* base = CVPixelBufferGetBaseAddress(pixels);
  const size_t stride = CVPixelBufferGetBytesPerRow(pixels);
  const uint8_t* px = base + (h * 6 / 10) * stride + (w / 2) * 4;
  const int light = px[2] > 128;  // BGRA: red channel
  // A frame counts as new when a row through the animation changed.
  uint64_t hash = 1469598103934665603ull;
  const uint8_t* row = base + (h / 2) * stride;
  for (size_t x = 0; x < w * 4; x += 4) hash = (hash ^ (row[x] | row[x + 1] << 8 | row[x + 2] << 16)) * 1099511628211ull;
  const uint8_t* text = base + (h * 9 / 100) * stride;  // the rAF counter's line
  for (size_t x = 0; x < w * 4 / 3; x += 4) hash = (hash ^ (text[x] | text[x + 1] << 8)) * 1099511628211ull;
  if (hash != _lastHash) ++_uniqueFrames;
  _lastHash = hash;
  if (_shotPath) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate((void*)base, w, h, 8, stride, cs,
                                             (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGImageRef image = CGBitmapContextCreateImage(ctx);
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage:image];
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:_shotPath
                                                                            atomically:YES];
    Out(@"shot %@ %zux%zu", _shotPath, w, h);
    CGImageRelease(image);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    _shotPath = nil;
  }
  CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
  _lastSeen = light;
  if (_waiting && light == _expect && displayed > _t0) {
    _waiting = NO;
    const double ms = MsFromTicks(displayed - _t0);
    [_latencies addObject:@(ms)];
    if ((int)_latencies.count >= _target) {
      [self reportLatency];
      dispatch_async(dispatch_get_main_queue(), ^{
        [self finish];
      });
      return;
    }
    const int64_t gap = 200 + arc4random_uniform(150);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, gap * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      [self nextInput];
    });
  }
}

- (void)reportLatency {
  NSArray* sorted = [_latencies sortedArrayUsingSelector:@selector(compare:)];
  const NSUInteger n = sorted.count;
  double sum = 0;
  for (NSNumber* v in sorted) sum += v.doubleValue;
  Out(@"result latency misses=%d n=%lu median=%.1f mean=%.1f p90=%.1f min=%.1f max=%.1f", _misses, n,
      [sorted[n / 2] doubleValue], sum / n, [sorted[MIN(n - 1, n * 9 / 10)] doubleValue],
      [sorted[0] doubleValue], [sorted[n - 1] doubleValue]);
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  Out(@"log capture stopped %@", error);
}

- (void)finish {
  [_stream stopCaptureWithCompletionHandler:nil];
  if (!_task) {
    [NSApp terminate:nil];
    return;
  }
  [self send:@"quit"];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (self->_task.running) [self->_task terminate];
    [NSApp terminate:nil];
  });
}
@end

int main(int argc, const char** argv) {
  @autoreleasepool {
    NSMutableDictionary* opts = [NSMutableDictionary dictionary];
    NSMutableArray* probe = [NSMutableArray array];
    BOOL rest = NO;
    for (int i = 1; i < argc; ++i) {
      NSString* a = @(argv[i]);
      if (rest) {
        [probe addObject:a];
      } else if ([a isEqualToString:@"--"]) {
        rest = YES;
      } else if ([a hasPrefix:@"--"]) {
        NSRange eq = [a rangeOfString:@"="];
        if (eq.location != NSNotFound)
          opts[[a substringWithRange:NSMakeRange(2, eq.location - 2)]] = [a substringFromIndex:eq.location + 1];
      }
    }
    for (NSString* key in @[ @"width", @"height" ])
      if (opts[key]) [probe addObject:[NSString stringWithFormat:@"--%@=%@", key, opts[key]]];
    NSApplication* app = [NSApplication sharedApplication];
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    Host* host = [[Host alloc] initWithOptions:opts probeArgs:probe];
    app.delegate = host;
    [app run];
  }
  return 0;
}
