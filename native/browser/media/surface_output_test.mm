// SPDX-License-Identifier: MIT
// SurfaceOutput end to end on this Mac's GPU: frames go to a port this test
// checks in, as an embedding app's view does. Both formats: the size and
// pixel format of each surface, its pixels, a popup drawn over the view, the
// timestamp, the color space tag, and frames dropped rather than drawn into
// while every surface is held.
#include "media/surface_output.h"
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>
#include <unistd.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr uint32_t kMagic = 0x47425331, kBgra = 0x42475241, kNv12 = 0x34323066;

struct Message {
  mach_msg_header_t header;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t surface;
  uint32_t magic, width, height, reserved;
  uint64_t timestamp;
  mach_msg_trailer_t trailer;
};

uint64_t NowMicroseconds() {
  mach_timebase_info_data_t info;
  mach_timebase_info(&info);
  return uint64_t(mach_absolute_time() * double(info.numer) / info.denom / 1000.0);
}

// A BGRA surface as CEF lends one: |color| everywhere, |marker| at (x, y).
IOSurfaceRef Source(int width, int height, const uint8_t color[4]) {
  NSDictionary* attributes = @{
    (id)kIOSurfaceWidth : @(width),
    (id)kIOSurfaceHeight : @(height),
    (id)kIOSurfaceBytesPerElement : @4,
    (id)kIOSurfacePixelFormat : @(kBgra)
  };
  IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)attributes);
  assert(surface);
  IOSurfaceLock(surface, 0, nullptr);
  auto* base = static_cast<uint8_t*>(IOSurfaceGetBaseAddress(surface));
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      std::memcpy(base + y * IOSurfaceGetBytesPerRow(surface) + x * 4, color, 4);
  IOSurfaceUnlock(surface, 0, nullptr);
  return surface;
}

void Put(IOSurfaceRef surface, int x, int y, const uint8_t color[4]) {
  IOSurfaceLock(surface, 0, nullptr);
  std::memcpy(static_cast<uint8_t*>(IOSurfaceGetBaseAddress(surface)) +
                  y * IOSurfaceGetBytesPerRow(surface) + x * 4,
              color, 4);
  IOSurfaceUnlock(surface, 0, nullptr);
}

std::vector<uint8_t> Pixel(IOSurfaceRef surface, size_t plane, int x, int y, int bytes) {
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const auto* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddressOfPlane(surface, plane));
  const auto* at = base + y * IOSurfaceGetBytesPerRowOfPlane(surface, plane) + x * bytes;
  std::vector<uint8_t> out(at, at + bytes);
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  return out;
}

class Receiver {
 public:
  Receiver() {
    name_ = "com.suitecut.surface-output-test." + std::to_string(getpid());
    assert(bootstrap_check_in(bootstrap_port, name_.c_str(), &port_) == KERN_SUCCESS);
  }
  ~Receiver() { mach_port_mod_refs(mach_task_self(), port_, MACH_PORT_RIGHT_RECEIVE, -1); }
  const std::string& name() const { return name_; }
  // The next frame's surface (+1, its use count raised as a viewer's), or
  // null when none comes within a second.
  IOSurfaceRef Next(Message& message) {
    std::memset(&message, 0, sizeof message);
    if (mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof message, port_, 1000,
                 MACH_PORT_NULL) != MACH_MSG_SUCCESS)
      return nullptr;
    assert(message.header.msgh_id == int(kMagic) && message.magic == kMagic);
    assert(message.header.msgh_size == 64 && message.reserved == 0);
    IOSurfaceRef surface = IOSurfaceLookupFromMachPort(message.surface.name);
    mach_port_deallocate(mach_task_self(), message.surface.name);
    if (surface) IOSurfaceIncrementUseCount(surface);
    return surface;
  }
  static void Done(IOSurfaceRef surface) {
    IOSurfaceDecrementUseCount(surface);
    CFRelease(surface);
  }

 private:
  std::string name_;
  mach_port_t port_ = MACH_PORT_NULL;
};
}  // namespace

int main() {
  @autoreleasepool {
    using suitecut::SurfaceOutput;
    assert(SurfaceOutput::ParseFormat("nv12") == SurfaceOutput::Format::nv12);
    assert(SurfaceOutput::ParseFormat("bgra") == SurfaceOutput::Format::bgra);
    assert(!SurfaceOutput::ParseFormat("BGRA") && !SurfaceOutput::ParseFormat(""));

    Receiver receiver;
    std::string error;
    assert(!SurfaceOutput::Open("com.suitecut.nobody-checked-this-in", SurfaceOutput::Format::bgra,
                                error) &&
           !error.empty());

    const uint8_t red[4] = {0, 0, 255, 255}, blue[4] = {255, 0, 0, 255},
                  green[4] = {0, 255, 0, 255};
    // CEF's surface is larger than the view; the visible part starts at (2, 3).
    IOSurfaceRef source = Source(64, 48, red);
    Put(source, 2 + 10, 3 + 5, blue);
    const SurfaceOutput::Rect visible{2, 3, 41, 31};

    // BGRA: the exact visible size, odd sides kept, the pixels as they were.
    {
      auto output = SurfaceOutput::Open(receiver.name(), SurfaceOutput::Format::bgra, error);
      assert(output && output->format() == SurfaceOutput::Format::bgra);
      const uint64_t before = NowMicroseconds();
      assert(output->Send(source, visible) == SurfaceOutput::Sent::delivered);
      Message message;
      IOSurfaceRef frame = receiver.Next(message);
      assert(frame);
      assert(message.width == 41 && message.height == 31);
      assert(message.timestamp >= before && message.timestamp <= NowMicroseconds());
      assert(IOSurfaceGetPixelFormat(frame) == kBgra && IOSurfaceGetWidth(frame) == 41 &&
             IOSurfaceGetHeight(frame) == 31);
      assert(Pixel(frame, 0, 0, 0, 4) == std::vector<uint8_t>(red, red + 4));
      assert(Pixel(frame, 0, 10, 5, 4) == std::vector<uint8_t>(blue, blue + 4));
      CFTypeRef space = IOSurfaceCopyValue(frame, kIOSurfaceColorSpace);
      assert(space);
      CFRelease(space);
      Receiver::Done(frame);

      // A popup is copied over the view at its place, clipped to the frame.
      IOSurfaceRef popup = Source(8, 8, green);
      output->SetPopup(popup, SurfaceOutput::Rect{0, 0, 8, 8}, SurfaceOutput::Rect{36, 1, 0, 0});
      assert(output->Send(source, visible) == SurfaceOutput::Sent::delivered);
      frame = receiver.Next(message);
      assert(frame);
      assert(Pixel(frame, 0, 36, 1, 4) == std::vector<uint8_t>(green, green + 4));
      assert(Pixel(frame, 0, 40, 8, 4) == std::vector<uint8_t>(green, green + 4));
      assert(Pixel(frame, 0, 35, 1, 4) == std::vector<uint8_t>(red, red + 4));
      assert(Pixel(frame, 0, 36, 9, 4) == std::vector<uint8_t>(red, red + 4));
      Receiver::Done(frame);
      output->SetPopup(nullptr, {}, {});
      CFRelease(popup);

      // Every surface held by the viewer: frames drop, nothing is drawn into.
      std::vector<IOSurfaceRef> held;
      for (int i = 0; i < 8; ++i) {
        if (output->Send(source, visible) != SurfaceOutput::Sent::delivered) break;
        IOSurfaceRef next = receiver.Next(message);
        assert(next);
        held.push_back(next);
      }
      assert(held.size() == 4);
      assert(output->Send(source, visible) == SurfaceOutput::Sent::dropped);
      for (auto surface : held) Receiver::Done(surface);
      assert(output->Send(source, visible) == SurfaceOutput::Sent::delivered);
      frame = receiver.Next(message);
      assert(frame);
      Receiver::Done(frame);
    }

    // NV12: even sides, '420f', BT.601 full-range luma of the page's pixels.
    {
      auto output = SurfaceOutput::Open(receiver.name(), SurfaceOutput::Format::nv12, error);
      assert(output && output->format() == SurfaceOutput::Format::nv12);
      assert(output->Send(source, visible) == SurfaceOutput::Sent::delivered);
      Message message;
      IOSurfaceRef frame = receiver.Next(message);
      assert(frame);
      assert(message.width == 40 && message.height == 30);
      assert(IOSurfaceGetPixelFormat(frame) == kNv12 && IOSurfaceGetPlaneCount(frame) == 2);
      // Red: Y = 0.299 * 255.
      const int luma = Pixel(frame, 0, 0, 0, 1)[0];
      assert(luma >= 74 && luma <= 78);
      Receiver::Done(frame);
    }
    CFRelease(source);
  }
  std::puts("surface_output_test: all checks passed");
  return 0;
}
