// SPDX-License-Identifier: MIT
// Measures a shared session's view frames the way an embedding app receives
// them: it says hello as a host, opens a tab, checks a Mach port in, attaches
// a view to it and counts what arrives.
//
//   clang++ -std=c++20 -O2 -fobjc-arc native/client/tools/view_frames_bench.mm \
//     -framework Foundation -framework IOSurface -lbsm -o view-frames-bench
//   view-frames-bench --session NAME --session-dir DIR --url URL [--seconds 10]
//     [--warmup 2] [--width 1280] [--height 800] [--scale S] [--fps N]
//     [--format nv12|bgra] [--json]
//
// The session must allow the URL's scheme (`--allow-schemes http,https,data`).
// It reports, over the measured seconds:
//   - frames and fps reached;
//   - latency from the engine receiving the paint (the message's timestamp)
//     to this process receiving the message, p50/p95/p99/max;
//   - CPU used by the engine and its helpers (GPU, renderers, network), in
//     total and per frame, from proc_pid_rusage;
//   - each frame's size and pixel format.
// Like a real viewer it holds each surface (its use count raised) until the
// next one arrives.
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#include <bsm/libbsm.h>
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
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr uint32_t kMagic = 0x47425331;  // 'GBS1'

struct Message {
  mach_msg_header_t header;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t surface;
  uint32_t magic, width, height, reserved;
  uint64_t timestamp;
  mach_msg_audit_trailer_t trailer;
};

double Ticks() {
  static const double scale = [] {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return double(info.numer) / info.denom;
  }();
  return scale;
}
uint64_t NowMicroseconds() { return uint64_t(mach_absolute_time() * Ticks() / 1000.0); }

[[noreturn]] void Fail(const std::string& what) {
  std::fprintf(stderr, "view-frames-bench: %s\n", what.c_str());
  std::exit(1);
}

class Connection {
 public:
  explicit Connection(const std::string& path) {
    fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof address.sun_path) Fail("socket path too long");
    std::strcpy(address.sun_path, path.c_str());
    if (connect(fd_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0)
      Fail("cannot connect to " + path);
  }
  NSDictionary* Request(NSString* op, NSDictionary* params) {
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
      if (![reply[@"id"] isEqual:@(id_)]) continue;
      if (![reply[@"ok"] boolValue])
        Fail(std::string(op.UTF8String) + " failed: " + [[reply[@"error"] description] UTF8String]);
      return reply[@"result"];
    }
  }

 private:
  void Write(const void* data, size_t size) {
    for (size_t done = 0; done < size;) {
      const auto n = write(fd_, static_cast<const char*>(data) + done, size - done);
      if (n <= 0) Fail("socket write failed");
      done += size_t(n);
    }
  }
  void Read(void* data, size_t size) {
    for (size_t done = 0; done < size;) {
      const auto n = read(fd_, static_cast<char*>(data) + done, size - done);
      if (n <= 0) Fail("socket closed");
      done += size_t(n);
    }
  }
  int fd_ = -1;
  int id_ = 0;
};

// CPU nanoseconds of a process and every descendant, by pid.
void Tree(pid_t pid, std::map<pid_t, std::string>& names) {
  char name[2 * MAXCOMLEN + 1] = {};
  proc_name(pid, name, sizeof name);
  char path[PROC_PIDPATHINFO_MAXSIZE] = {};
  proc_pidpath(pid, path, sizeof path);
  std::string label = name;
  // Helpers share a name; their --type tells them apart.
  if (std::strstr(path, "Helper")) {
    label = std::string(std::strrchr(path, '/') + 1);
  }
  names[pid] = label;
  std::vector<pid_t> children(256);
  const int count = proc_listchildpids(pid, children.data(), int(children.size() * sizeof(pid_t)));
  for (int i = 0; i < count; ++i)
    if (children[i] > 0) Tree(children[i], names);
}
std::map<pid_t, uint64_t> Cpu(const std::map<pid_t, std::string>& names) {
  std::map<pid_t, uint64_t> out;
  for (const auto& [pid, _] : names) {
    rusage_info_v2 info{};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&info)) == 0)
      out[pid] = uint64_t((info.ri_user_time + info.ri_system_time) * Ticks());
  }
  return out;
}

struct Stats {
  std::mutex lock;
  bool counting = false;
  std::vector<double> latencies;  // ms
  std::map<std::string, int> sizes;
  int frames = 0;
  int foreign = 0;
};

double Percentile(std::vector<double> values, double p) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  return values[std::min(values.size() - 1, size_t(p * (values.size() - 1) + 0.5))];
}

std::string FourCC(uint32_t format) {
  char text[5] = {char(format >> 24), char(format >> 16), char(format >> 8), char(format), 0};
  return text;
}
}  // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    std::string session, directory, url, format;
    double seconds = 10, warmup = 2, scale = 0;
    int width = 1280, height = 800, fps = 0;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
      const std::string argument = argv[i];
      auto value = [&]() -> std::string {
        if (i + 1 >= argc) Fail("missing value for " + argument);
        return argv[++i];
      };
      if (argument == "--session")
        session = value();
      else if (argument == "--session-dir")
        directory = value();
      else if (argument == "--url")
        url = value();
      else if (argument == "--seconds")
        seconds = std::stod(value());
      else if (argument == "--warmup")
        warmup = std::stod(value());
      else if (argument == "--width")
        width = std::stoi(value());
      else if (argument == "--height")
        height = std::stoi(value());
      else if (argument == "--scale")
        scale = std::stod(value());
      else if (argument == "--fps")
        fps = std::stoi(value());
      else if (argument == "--format")
        format = value();
      else if (argument == "--json")
        json = true;
      else
        Fail("unknown argument " + argument);
    }
    if (session.empty() || directory.empty() || url.empty())
      Fail("--session, --session-dir and --url are required");

    Connection connection(directory + "/" + session + ".sock");
    NSDictionary* hello = connection.Request(
        @"hello",
        @{@"protocols" : @[ @1 ],
          @"owner" : @"bench",
          @"role" : @"host"});
    const pid_t engine = pid_t([hello[@"engine"][@"pid"] intValue]);
    NSArray* capabilities = hello[@"capabilities"];
    NSDictionary* tab = connection.Request(@"tabs.open", @{@"url" : @(url.c_str())});
    NSNumber* page = tab[@"page"];

    const std::string name = "com.suitecut.view-frames-bench." + std::to_string(getpid());
    mach_port_t port = MACH_PORT_NULL;
    if (bootstrap_check_in(bootstrap_port, name.c_str(), &port) != KERN_SUCCESS)
      Fail("cannot check in " + name);
    mach_port_limits_t limits{MACH_PORT_QLIMIT_LARGE};
    mach_port_set_attributes(mach_task_self(), port, MACH_PORT_LIMITS_INFO,
                             reinterpret_cast<mach_port_info_t>(&limits),
                             MACH_PORT_LIMITS_INFO_COUNT);

    Stats stats;
    std::atomic<bool> running{true};
    std::thread receiver([&] {
      IOSurfaceRef held = nullptr;
      while (running) {
        Message message{};
        const auto result = mach_msg(&message.header,
                                     MACH_RCV_MSG | MACH_RCV_TIMEOUT |
                                         MACH_RCV_TRAILER_TYPE(MACH_MSG_TRAILER_FORMAT_0) |
                                         MACH_RCV_TRAILER_ELEMENTS(MACH_RCV_TRAILER_AUDIT),
                                     0, sizeof message, port, 100, MACH_PORT_NULL);
        if (result == MACH_RCV_TIMED_OUT) continue;
        if (result != MACH_MSG_SUCCESS) break;
        const uint64_t received = NowMicroseconds();
        if (message.magic != kMagic || message.header.msgh_id != kMagic) {
          mach_msg_destroy(&message.header);
          continue;
        }
        IOSurfaceRef surface = IOSurfaceLookupFromMachPort(message.surface.name);
        mach_port_deallocate(mach_task_self(), message.surface.name);
        if (!surface) continue;
        IOSurfaceIncrementUseCount(surface);
        {
          std::lock_guard lock(stats.lock);
          if (audit_token_to_pid(message.trailer.msgh_audit) != engine) ++stats.foreign;
          if (stats.counting) {
            ++stats.frames;
            stats.latencies.push_back((double(received) - double(message.timestamp)) / 1000.0);
            stats.sizes[std::to_string(message.width) + "x" + std::to_string(message.height) + " " +
                        FourCC(IOSurfaceGetPixelFormat(surface))]++;
          }
        }
        if (held) {
          IOSurfaceDecrementUseCount(held);
          CFRelease(held);
        }
        held = surface;
      }
      if (held) {
        IOSurfaceDecrementUseCount(held);
        CFRelease(held);
      }
    });

    NSMutableDictionary* resize = [@{
      @"view" : page,
      @"width" : @(width),
      @"height" : @(height)
    } mutableCopy];
    NSMutableDictionary* attach = [@{
      @"page" : page,
      @"sink" : @{@"kind" : @"mach-bootstrap", @"name" : @(name.c_str())}
    } mutableCopy];
    if (scale > 0) attach[@"scale"] = @(scale);
    if (fps > 0) attach[@"fps"] = @(fps);
    if (!format.empty()) attach[@"format"] = @(format.c_str());
    NSDictionary* resized = connection.Request(@"view.resize", resize);
    NSDictionary* attached = connection.Request(@"view.attach", attach);

    std::this_thread::sleep_for(std::chrono::duration<double>(warmup));
    std::map<pid_t, std::string> names;
    Tree(engine, names);
    const auto before = Cpu(names);
    const uint64_t started = NowMicroseconds();
    {
      std::lock_guard lock(stats.lock);
      stats.counting = true;
    }
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    {
      std::lock_guard lock(stats.lock);
      stats.counting = false;
    }
    const double elapsed = (NowMicroseconds() - started) / 1e6;
    const auto after = Cpu(names);
    connection.Request(@"view.detach", @{@"view" : page});
    connection.Request(@"tabs.close", @{@"page" : page});
    running = false;
    receiver.join();

    std::map<std::string, double> by_process;  // ms of CPU
    double total = 0;
    for (const auto& [pid, label] : names) {
      if (!before.contains(pid) || !after.contains(pid)) continue;
      const double ms = (after.at(pid) - before.at(pid)) / 1e6;
      by_process[pid == engine ? "engine" : label] += ms;
      total += ms;
    }
    std::lock_guard lock(stats.lock);
    const double reached = stats.frames / elapsed;
    NSMutableDictionary* report = [@{
      @"url" : @(url.c_str()),
      @"seconds" : @(elapsed),
      @"frames" : @(stats.frames),
      @"fps" : @(reached),
      @"latencyMs" : @{
        @"p50" : @(Percentile(stats.latencies, .5)),
        @"p95" : @(Percentile(stats.latencies, .95)),
        @"p99" : @(Percentile(stats.latencies, .99)),
        @"max" : @(Percentile(stats.latencies, 1))
      },
      @"cpuMs" : @(total),
      @"cpuPercent" : @(total / elapsed / 10),
      @"cpuMsPerFrame" : stats.frames ? @(total / stats.frames) : [NSNull null],
      @"foreignFrames" : @(stats.foreign),
      @"resize" : resized,
      @"attach" : attached,
      @"capabilities" : capabilities
    } mutableCopy];
    NSMutableDictionary* processes = [NSMutableDictionary dictionary];
    for (const auto& [label, ms] : by_process) processes[@(label.c_str())] = @(ms);
    report[@"cpuMsByProcess"] = processes;
    NSMutableDictionary* sizes = [NSMutableDictionary dictionary];
    for (const auto& [size, count] : stats.sizes) sizes[@(size.c_str())] = @(count);
    report[@"frameSizes"] = sizes;
    if (json) {
      NSData* data = [NSJSONSerialization dataWithJSONObject:report
                                                     options:NSJSONWritingSortedKeys
                                                       error:nil];
      std::fwrite(data.bytes, 1, data.length, stdout);
      std::fputc('\n', stdout);
    } else {
      std::printf("%s\n", report.description.UTF8String);
    }
  }
  return 0;
}
