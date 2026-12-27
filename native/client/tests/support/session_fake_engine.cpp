// SPDX-License-Identifier: MIT
// A controlled engine for session service tests. It is not a browser and
// makes no browser claim: it answers the commands the session sends, keeps
// a title per page, and writes every command it receives to
// <profile>/commands.log so tests can check what reached the engine.
//
// Evaluate expressions that steer it:
//   slow:N       answer after N milliseconds, without blocking other commands
//   popup        open a popup: a page-created event whose opener is this page
//   close-self   report this page closed, as if the page called window.close()
//   popup-close-self  open a popup, then close this page, in one step
//   exit         stop the engine without answering
//   dialog:TYPE:MESSAGE  open a JavaScript dialog (alert, confirm, prompt or
//                beforeunload); while the page's dialogs are subscribed it is
//                held for an answer and reported, otherwise answered by default
//   cursor:NAME  report a cursor change (host events only)
//   ime          report an IME composition range (host events only)
//   file:MODE    a page's file chooser (open, openMultiple, openFolder, save)
//   permission:NAME, auth, auth:agent (the context has credentials for it),
//   certificate  a person's prompt; with host events and the page's prompts
//                subscribed it is held and reported, as the engine does
//   download     start a download; it is reported created at once
//   anything else answers 42
// A code-mode script page (expressions that name __suitecutRun) is played, not
// run: code that reads `SCRIPT [{"tool":...,"arguments":{...}}, ...]` asks
// for those tool calls in order and returns their results as an array; a call
// that is refused ends it with that refusal as its error.
// Contexts: `create` makes one, with `profile` a saved profile's (checked as
// the engine checks its name; refused when <profile>/no-saved-profiles
// exists, as an engine launched without a persistent profile refuses, and
// while another context has the profile open, as the engine refuses), else
// off the record; a context's `newPage` takes 1.5 s while
// <profile>/slow-new-page exists. `close` drops a context with its pages.
// `addCookies` checks each cookie as the engine's ParseCookie does and refuses the whole
// batch for one bad cookie; the jar it lands in (default, saved:NAME, or the
// context's own) is written to <profile>/jar-<jar>.json, one cookie per
// name|domain|path, last write wins. A cookie named __engine_exit__ stops the
// engine without answering.
// With --suitecut-host-events=1 it reports hostEvents in ready, sends host
// packets (loading, progress, title) around each navigation, takes host
// commands, and reports held dialogs closed when a navigation resets them.
// A host answer's password is written to commands.log as "<redacted>", so
// tests can look for the real one anywhere else.
// Evaluating "crash" kills the page's renderer ("crash:loading" during a
// load it starts first): a pagecrash packet follows
// the answer, and every later command on the page but recoverPage is refused
// as the engine refuses it ("Browser renderer terminated"). "crash:late"
// sends the pagecrash only after the first refused navigation. recoverPage on a crashed
// page commits its target (its url, else the page's URL) with a navigation
// packet, then pagerecovered, and answers; on a live page it is refused as
// the engine refuses it. A target URL containing "unresolved" fails the
// recovery as the engine does when its load fails (a loaderror, and the page
// stays crashed); one containing "crash-on-load" crashes it again; one
// containing "norecover" is refused as a page that must be recreated.
// A recovery to a URL containing "hangs", or the next plain one after
// evaluating "recovery:hangs", loads without answering, as from a server that
// never does, until the host's stop (it fails, and the page stays as it was),
// a recoverPage with a target (which takes its place, and whose outcome is
// also its own) or the page's close. A plain recoverPage joins it. With
// nothing under way, a stop on such a page just succeeds.
// "loaderror:bare" and "loaderror:empty" send loaderror events with an
// unnamed code and with no fields; "stray" sends crash, recovery and load
// error packets for page 9999, which no tab has.
// With SUITECUT_FAKE_OLD_ENGINE=1 in its environment it is an engine from
// before load errors: no loadErrors or recoverTarget in ready, no loaderror,
// and recoverPage ignores its target and reloads.
// With host events, navigating to a URL containing "unresolved" commits an
// error page: loading, navigation, a loaderror host event (-105,
// ERR_NAME_NOT_RESOLVED) and loading again, then an engine error.
// An https URL whose path starts /certified shows a certificate (a certificate
// host event), and one whose path starts /selfsigned is refused for one
// (-202, ERR_CERT_AUTHORITY_INVALID, with its details in the loaderror) until
// the certificate action accepts it, which only a localhost origin's can be.
// An engine from before load errors reports no certificates either, and puts
// no page to sleep; its recoveries don't hang, and a stop on a crashed page is
// refused.
// Evaluating "activity:WORDS" (any of audible, capturing, edited) sets what
// the page says of itself when the activity action asks, and "typed" what the
// engine reports at once, by an activity event. The sleep action refuses a
// page with any of them; else the page is one whose renderer died, with a
// sleeping event and no pagecrash, until recoverPage. "sleep:slowly" makes
// the next sleep take 400 ms. A listing asks for activity on every tab, so
// commands.log leaves those out.
// Navigating to a URL containing "fail" answers with an engine error; one
// ending in /auth or /auth-agent then asks for a login (as auth, auth:agent),
// and one ending in /download starts a download (/download-slow one that
// stays in progress until it is cancelled). A
// command for a page that is not open fails, as it does in the engine.
//
// With host events it also reports layerViews: `newPage {layer:true}` makes a
// layer page, which refuses surfaceOutput with a port and takes `layerView`
// attach/place (screenRect: the page takes its size, at scale 2), visible
// and detach. Its contextId is 4000000001, a string as the engine sends it.
//
// On macOS, surfaceOutput with a bootstrap name sends a real IOSurface frame
// there in the engine's 64-byte message, sized as the page's viewport times
// its scale (--suitecut-scale until a viewport command sets one), and again
// after each viewport change. It is 420f with even sides, or BGRA at the
// exact size for format "bgra". Each real
// frame is followed by a forged one (2x2) from a forked child process, which
// a receiver that checks the sender must drop.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "suitecut/json.hpp"

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using suitecut::Json;
namespace {
// The page's side of a code-mode run, as the runner sees it.
struct Script {
  Json::array calls, results;
  std::size_t next = 0;
  bool failed = false;
  std::string failure;
  // A JSON string literal that starts at `from` in `text`, decoded.
  static std::string literal(const std::string& text, std::size_t from) {
    std::size_t end = from + 1;
    while (end < text.size() && text[end] != '"') end += text[end] == '\\' ? 2 : 1;
    return Json::parse(text.substr(from, end - from + 1)).as_string();
  }
  Json step(const std::string& expression) {
    const auto text = [](const std::string& value) {
      return Json{{"type", "string"}, {"value", value}};
    };
    if (expression.find(".next()") != std::string::npos) {
      if (failed)
        return text(Json{{"done", Json{{"ok", false}, {"error", failure}, {"logs", Json::array{}}}}}
                        .dump());
      if (next < calls.size()) {
        auto call = calls[next++];
        call["id"] = static_cast<std::int64_t>(next);
        return text(Json{{"call", std::move(call)}}.dump());
      }
      return text(Json{{"done", Json{{"ok", true},
                                     {"value", results},
                                     {"logs", Json::array{"ran " + std::to_string(next)}}}}}
                      .dump());
    }
    if (const auto at = expression.find(".settle("); at != std::string::npos) {
      const bool ok = expression.compare(expression.find(',', at) + 1, 4, "true") == 0;
      const auto quote = expression.find('"', at);
      const auto answer = quote == std::string::npos ? std::string() : literal(expression, quote);
      if (ok)
        results.push_back(answer.empty() ? Json{} : Json::parse(answer));
      else {
        failed = true;
        failure = answer;
      }
      return Json{{"type", "boolean"}, {"value", true}};
    }
    if (expression.find(".logs()") != std::string::npos) return text("[]");
    // A new run: the code is the last argument of the function it is built as.
    const std::string before = "'console', ";
    const auto code = literal(expression, expression.find(before) + before.size());
    *this = Script{};
    if (code.starts_with("SCRIPT "))
      calls = Json::parse(code.substr(7)).as_array();
    else {
      failed = true;
      failure = "SyntaxError: not a SCRIPT";
    }
    return Json{{"type", "boolean"}, {"value", true}};
  }
};

#ifdef __APPLE__
struct FrameMessage {
  mach_msg_header_t header;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t surface;
  std::uint32_t magic, width, height, reserved;
  std::uint64_t timestamp;
};
bool send_frame(mach_port_t to, mach_port_t right, std::uint32_t width, std::uint32_t height) {
  FrameMessage message{};
  message.header.msgh_bits =
      MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, 0, MACH_MSGH_BITS_COMPLEX);
  message.header.msgh_size = sizeof message;
  message.header.msgh_remote_port = to;
  message.header.msgh_id = 0x47425331;
  message.body.msgh_descriptor_count = 1;
  message.surface.name = right;
  message.surface.disposition = MACH_MSG_TYPE_MOVE_SEND;
  message.surface.type = MACH_MSG_PORT_DESCRIPTOR;
  message.magic = 0x47425331;
  message.width = width;
  message.height = height;
  message.timestamp = mach_absolute_time() / 1000;
  return mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof message, 0,
                  MACH_PORT_NULL, 1000, MACH_PORT_NULL) == MACH_MSG_SUCCESS;
}
// One real frame from this process, then a forged one from a child.
void send_frames(const std::string& name, int width, int height, bool bgra) {
  mach_port_t to = MACH_PORT_NULL;
  if (bootstrap_look_up(bootstrap_port, name.c_str(), &to) != KERN_SUCCESS) return;
  const auto w = static_cast<std::uint32_t>(width) & (bgra ? ~0u : ~1u),
             h = static_cast<std::uint32_t>(height) & (bgra ? ~0u : ~1u);
  const int format = bgra ? 0x42475241 : 0x34323066, plane_count = bgra ? 1 : 2,
            bytes_per_element[2] = {bgra ? 4 : 1, 2},
            widths[2] = {static_cast<int>(w), static_cast<int>(w / 2)},
            heights[2] = {static_cast<int>(h), static_cast<int>(h / 2)};
  CFMutableArrayRef planes = CFArrayCreateMutable(nullptr, 2, &kCFTypeArrayCallBacks);
  for (int i = 0; i < plane_count; ++i) {
    CFMutableDictionaryRef plane = CFDictionaryCreateMutable(
        nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int row = widths[i] * bytes_per_element[i];
    const auto put = [&](CFStringRef key, int value) {
      CFNumberRef number = CFNumberCreate(nullptr, kCFNumberIntType, &value);
      CFDictionarySetValue(plane, key, number);
      CFRelease(number);
    };
    put(kIOSurfacePlaneWidth, widths[i]);
    put(kIOSurfacePlaneHeight, heights[i]);
    put(kIOSurfacePlaneBytesPerElement, bytes_per_element[i]);
    put(kIOSurfacePlaneBytesPerRow, row);
    CFArrayAppendValue(planes, plane);
    CFRelease(plane);
  }
  CFMutableDictionaryRef properties = CFDictionaryCreateMutable(
      nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  const auto put = [&](CFStringRef key, int value) {
    CFNumberRef number = CFNumberCreate(nullptr, kCFNumberIntType, &value);
    CFDictionarySetValue(properties, key, number);
    CFRelease(number);
  };
  put(kIOSurfaceWidth, static_cast<int>(w));
  put(kIOSurfaceHeight, static_cast<int>(h));
  put(kIOSurfacePixelFormat, format);
  if (bgra) {
    put(kIOSurfaceBytesPerElement, 4);
    put(kIOSurfaceBytesPerRow, static_cast<int>(w) * 4);
  } else {
    CFDictionarySetValue(properties, kIOSurfacePlaneInfo, planes);
  }
  IOSurfaceRef surface = IOSurfaceCreate(properties);
  CFRelease(planes);
  CFRelease(properties);
  if (surface) {
    if (!send_frame(to, IOSurfaceCreateMachPort(surface), w, h)) {
    }
    CFRelease(surface);
  }
  // A forged frame: any send right, from another process.
  const pid_t child = ::fork();
  if (child == 0) {
    mach_port_t target = MACH_PORT_NULL, fake = MACH_PORT_NULL;
    if (bootstrap_look_up(bootstrap_port, name.c_str(), &target) == KERN_SUCCESS &&
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &fake) == KERN_SUCCESS &&
        mach_port_insert_right(mach_task_self(), fake, fake, MACH_MSG_TYPE_MAKE_SEND) ==
            KERN_SUCCESS)
      send_frame(target, fake, 2, 2);
    ::_exit(0);
  }
  if (child > 0) ::waitpid(child, nullptr, 0);
  mach_port_deallocate(mach_task_self(), to);
}
#endif

std::mutex out_mutex;
void packet(Json header, const std::string& data = {}) {
  header["version"] = 1;
  header["bytes"] = data.size();
  const auto text = header.dump();
  const auto length = static_cast<std::uint32_t>(text.size());
  const char prefix[4]{static_cast<char>(length), static_cast<char>(length >> 8),
                       static_cast<char>(length >> 16), static_cast<char>(length >> 24)};
  std::lock_guard lock(out_mutex);
  std::cout.write(prefix, 4).write(text.data(), static_cast<std::streamsize>(text.size()));
  std::cout.write(data.data(), static_cast<std::streamsize>(data.size())).flush();
}
bool host_events = false;
bool old_engine = false;
void ready(int page) {
  Json capabilities{{"frameSubscription", true}};
  if (host_events) {
    capabilities["hostEvents"] = true;
    capabilities["layerViews"] = true;
    capabilities["hostScreen"] = true;
    if (!old_engine) {
      capabilities["loadErrors"] = true;
      capabilities["recoverTarget"] = true;
      capabilities["certificates"] = true;
      capabilities["sleep"] = true;
      capabilities["mute"] = true;
    }
  }
  packet(Json{{"type", "ready"},
              {"pageId", page},
              {"cefVersion", "session-fake"},
              {"timestampMs", 1},
              {"capabilities", std::move(capabilities)}});
}
void respond(std::int64_t id, bool ok, const std::string& error, const Json& result) {
  packet(Json{{"type", "response"}, {"id", id}, {"ok", ok}, {"error", error}}, result.dump());
}
void context_event(const Json& event) { packet(Json{{"type", "context"}}, event.dump()); }
void host_event(int page, const Json& event) {
  packet(Json{{"type", "host"}, {"pageId", page}}, event.dump());
}
void dialog_event(int page, const Json& dialog) {
  packet(Json{{"type", "dialog"}, {"pageId", page}}, dialog.dump());
}
void download_event(int page, const Json& download) {
  packet(Json{{"type", "download"}, {"pageId", page}}, download.dump());
}
Json fake_certificate(bool trusted) {
  const auto name = [](const char* common, const char* organization) {
    return Json{{"name", common}, {"commonName", common}, {"organization", organization}};
  };
  return Json{{"subject", name("fake.test", "")},    {"issuer", name("Fake Root", "Fake CA")},
              {"validFrom", 1700000000000.0},        {"expires", 4102444800000.0},
              {"sha256", trusted ? "aa11" : "bb22"}, {"trusted", trusted}};
}
Json activity_of(const std::set<std::string>& words) {
  Json out = Json::object{};
  for (const auto* key : {"audible", "capturing", "edited"}) out[key] = words.contains(key);
  return out;
}
std::string origin_of(const std::string& url) { return url.substr(0, url.find('/', 8)); }
// The engine's rules for a saved profile's name and for one cookie.
bool saved_name(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (const unsigned char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
          c == '_'))
      return false;
  return true;
}
std::string cookie_error(const Json& cookie) {
  if (!cookie.is_object() || !cookie.contains("name") || !cookie.at("name").is_string() ||
      !cookie.contains("value") || !cookie.at("value").is_string())
    return "Cookie name and value must be strings";
  static const std::set<std::string> fields{"name",
                                            "value",
                                            "url",
                                            "domain",
                                            "path",
                                            "expires",
                                            "httpOnly",
                                            "secure",
                                            "sameSite",
                                            "partitionKey",
                                            "partitionKeyHasCrossSiteAncestor"};
  for (const auto& [key, value] : cookie.as_object()) {
    if (!fields.contains(key)) return "Unsupported native cookie attribute: " + key;
    if ((key == "url" || key == "domain" || key == "path" || key == "sameSite") &&
        !value.is_string())
      return "Cookie string attribute has invalid type";
    if ((key == "httpOnly" || key == "secure") && !value.is_bool())
      return "Cookie boolean attribute has invalid type";
    if (key == "expires" && !value.is_number()) return "Cookie expires must be a number";
  }
  const auto text = [&](const char* key) {
    return cookie.contains(key) ? cookie.at(key).as_string() : std::string();
  };
  if (text("name").find_first_of(";\r\n") != std::string::npos ||
      text("value").find_first_of(";\r\n") != std::string::npos)
    return "Cookie attributes contain disallowed characters";
  if (text("url").empty()) {
    const auto domain = text("domain"), path = text("path");
    if (domain.empty() || path.empty() || path.front() != '/' ||
        domain.find_first_of("/\r\n;: ") != std::string::npos)
      return "Cookie should have a url or a domain/path pair";
  }
  const auto same = text("sameSite");
  if (!same.empty() && same != "Strict" && same != "Lax" && same != "None")
    return "Invalid cookie sameSite";
  return "";
}
}  // namespace

int main(int argc, char** argv) {
  std::string profile;
  int scale = 1, width = 1280, height = 720;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument.starts_with("--suitecut-profile=")) profile = argument.substr(19);
    if (argument.starts_with("--suitecut-scale=")) scale = std::stoi(argument.substr(17));
    if (argument.starts_with("--suitecut-width=")) width = std::stoi(argument.substr(17));
    if (argument.starts_with("--suitecut-height=")) height = std::stoi(argument.substr(18));
    if (argument == "--suitecut-host-events=1") host_events = true;
    if (const char* old = std::getenv("SUITECUT_FAKE_OLD_ENGINE"); old && std::string(old) == "1")
      old_engine = true;
  }
  std::map<int, std::pair<int, int>> viewports;  // CSS size per page
  std::map<int, double> scales;                  // device pixels per CSS pixel, per page
  std::set<int> bgra;                            // pages whose output asked for BGRA
  std::set<int> layer_pages, layer_attached;     // remote-layer pages; with a view
  std::map<int, bool> person;                    // a person's prompts held, per page
  // Page zoom, find text, menus a host takes, and the open menu, per page.
  std::map<int, double> zooms;
  std::map<int, std::string> finding;
  std::map<int, int> found_active;
  std::map<int, bool> menus;
  std::map<int, int> open_menus;
  int menu_sequence = 0;
  struct Held {
    int page;
    Json opened;
  };
  std::map<std::string, Held> held;  // a person's prompts: engine id -> page, opened event
  int prompt_sequence = 0, download_sequence = 0;
  // Slow downloads still in progress, and those a cancel stopped.
  std::set<std::string> slow_downloads, canceled_downloads;
  std::map<int, std::string> outputs;  // bootstrap name per page with a view
  std::set<int> crashed, crash_late;   // pages whose renderer died; of those, not yet reported
  std::map<int, std::string> urls;     // each page's committed URL
  std::set<int> certified;             // pages that show a certificate
  std::map<int, std::string> refused;  // the origin each page's certificate was refused for
  std::set<std::string> accepted;      // "context origin" the host accepted it for
  std::map<int, std::set<std::string>> activity;  // what each page says of itself
  bool sleep_slowly = false;
  std::set<int> hang_next;                         // pages whose next plain recovery hangs
  std::map<int, std::vector<std::int64_t>> hangs;  // the unanswered recoverPage ids, per page
  std::ofstream log;
  if (!profile.empty()) log.open(profile + "/commands.log", std::ios::app);
  try {
    ready(1);
    int next_page = 1;
    std::map<int, std::string> titles{{1, ""}};
    std::map<int, Script> scripts;
    int next_context = 1;
    std::map<int, std::string> context_jar{{1, "default"}};  // context -> its cookie jar
    std::map<int, int> page_context{{1, 1}};
    std::map<std::string, std::map<std::string, Json>> jars;  // jar -> name|domain|path -> cookie
    auto save_jar = [&](const std::string& jar) {
      if (profile.empty()) return;
      Json::array cookies;
      for (const auto& [key, cookie] : jars[jar]) {
        (void)key;
        cookies.push_back(cookie);
      }
      std::ofstream out(profile + "/jar-" + jar + ".json", std::ios::trunc);
      out << Json(std::move(cookies)).dump();
    };
    std::map<int, bool> subscribed;                       // dialogs held for an answer, per page
    std::map<std::string, std::pair<int, Json>> dialogs;  // held: id -> page, opened event
    int dialog_sequence = 0;
    // As the engine's reset on navigation: each held dialog is dropped, and
    // with host events reported closed.
    auto reset_dialogs = [&](int on, std::vector<std::pair<int, Json>>& out) {
      for (auto it = dialogs.begin(); it != dialogs.end();) {
        if (it->second.first != on) {
          ++it;
          continue;
        }
        if (host_events) {
          auto closed = it->second.second;
          closed["state"] = "closed";
          closed["reason"] = "reset";
          out.emplace_back(on, std::move(closed));
        }
        it = dialogs.erase(it);
      }
    };
    // Ends a hanging recovery: every recoverPage that waits for it gets this
    // answer, and the page loads no more.
    auto settle_recovery = [&](int on, bool ok, const std::string& error, const Json& result) {
      const auto waiting = hangs.extract(on);
      if (waiting.empty()) return;
      host_event(on, Json{{"event", "loading"},
                          {"loading", false},
                          {"canGoBack", true},
                          {"canGoForward", false}});
      for (const auto id : waiting.mapped()) respond(id, ok, error, result);
    };
    std::vector<std::thread> slow;
    std::string line;
    while (std::getline(std::cin, line)) {
      const auto request = Json::parse(line);
      if (log && !(request.contains("action") && request.at("action") == Json("activity"))) {
        if (request.contains("answer") && request.at("answer").is_object() &&
            request.at("answer").contains("password")) {
          auto redacted = request;
          redacted["answer"]["password"] = "<redacted>";
          log << redacted.dump() << '\n' << std::flush;
        } else {
          log << line << '\n' << std::flush;
        }
      }
      const auto id = request.at("id").as_int();
      const auto command = request.at("command").as_string();
      const int page =
          request.contains("pageId") ? static_cast<int>(request.at("pageId").as_int()) : 0;
      Json result = Json::object{};
      bool ok = true;
      std::string error;
      int child_ready = 0, frames_for = 0;
      std::vector<Json> after;
      std::vector<std::pair<int, Json>> after_dialogs, after_host;
      bool report_crash = false;
      if (command != "context" && !titles.contains(page)) {
        ok = false;
        error = "No page " + std::to_string(page);
      } else if (command != "context" && command != "recoverPage" && crashed.contains(page) &&
                 !(command == "host" &&
                   (request.at("action") == Json("stop") || request.at("action") == Json("mute")) &&
                   !old_engine)) {
        ok = false;
        error = "Browser renderer terminated";
        // Late: only once a navigation is refused, so the session meets the
        // refusal before the packet.
        if (command == "navigate" || command == "navigateFrame" || command == "reload" ||
            command == "historyBack" || command == "historyForward")
          report_crash = crash_late.erase(page) > 0;
      } else if (command == "recoverPage") {
        if (!crashed.contains(page)) {
          ok = false;
          error = "Native renderer recovery requires a failed, open page";
        } else {
          const auto target = !old_engine && request.contains("url") ? request.at("url").as_string()
                              : urls.contains(page)                  ? urls[page]
                                                                     : "about:blank";
          const bool aimed =
              !old_engine && (request.contains("url") || request.contains("history"));
          const bool joins = !aimed && hangs.contains(page);
          if (joins || (!old_engine && (target.find("hangs") != std::string::npos ||
                                        (!aimed && hang_next.erase(page) > 0)))) {
            if (host_events && !hangs.contains(page))
              host_event(page, Json{{"event", "loading"},
                                    {"loading", true},
                                    {"canGoBack", true},
                                    {"canGoForward", false}});
            hangs[page].push_back(id);
            continue;
          }
          if (target.find("norecover") != std::string::npos) {
            ok = false;
            error =
                "Native WebSocket renderer ownership retired; recreate the page before routing "
                "again";
          } else if (target.find("crash-on-load") != std::string::npos) {
            ok = false;
            error = "Browser renderer terminated";
            report_crash = true;
          } else if (target.find("unresolved") != std::string::npos) {
            if (host_events && !old_engine)
              host_event(page, Json{{"event", "loaderror"},
                                    {"code", -105},
                                    {"name", "ERR_NAME_NOT_RESOLVED"},
                                    {"url", target}});
            ok = false;
            error = "Native renderer recovery navigation failed (error -105)";
          } else {
            crashed.erase(page);
            crash_late.erase(page);
            activity.erase(page);
            urls[page] = target;
            titles[page] = "Title of " + target;
            packet(Json{{"type", "navigation"}, {"pageId", page}, {"url", target}});
            packet(Json{{"type", "pagerecovered"}, {"pageId", page}, {"rendererGeneration", 2}});
            result = Json{{"url", target}, {"status", 200}};
          }
          settle_recovery(page, ok, error, result);
        }
      } else if (command == "context") {
        const auto action = request.at("action").as_string();
        const auto& params = request.at("params");
        if (action == "newPage") {
          const int context = static_cast<int>(params.at("contextId").as_int());
          if (!context_jar.contains(context)) {
            ok = false;
            error = "Native browser context is closed or unknown";
          } else {
            // A page that takes a while, so a test can act while it opens.
            if (std::filesystem::exists(profile + "/slow-new-page"))
              std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            child_ready = ++next_page;
            titles[child_ready] = "";
            page_context[child_ready] = context;
            if (params.contains("layer") && params.at("layer") == Json(true))
              layer_pages.insert(child_ready);
            result = Json{{"pageId", child_ready}, {"contextId", params.at("contextId")}};
          }
        } else if (action == "create") {
          if (params.contains("profile")) {
            const auto& named = params.at("profile");
            if (!named.is_string() || !saved_name(named.as_string())) {
              ok = false;
              error = "Native context profile must be 1 to 64 letters, digits, '-' or '_'";
            } else if (std::filesystem::exists(profile + "/no-saved-profiles")) {
              ok = false;
              error = "Saved profiles need an engine launched with a persistent profile";
            } else if (std::any_of(context_jar.begin(), context_jar.end(), [&](const auto& entry) {
                         return entry.second == "saved-" + named.as_string();
                       })) {
              // As the engine: one context per saved profile at a time.
              ok = false;
              error = "The saved profile is open in another context; use that one";
            } else {
              context_jar[++next_context] = "saved-" + named.as_string();
            }
          } else {
            ++next_context;
            context_jar[next_context] = "otr-" + std::to_string(next_context);
          }
          if (ok) result = Json{{"contextId", next_context}};
        } else if (action == "close") {
          const int context = static_cast<int>(params.at("contextId").as_int());
          if (context != 1 && context_jar.contains(context)) {
            const auto jar = context_jar.at(context);
            context_jar.erase(context);
            // Off the record: its cookies go with it.
            if (jar.starts_with("otr-")) jars.erase(jar);
            for (auto it = page_context.begin(); it != page_context.end();) {
              if (it->second != context) {
                ++it;
                continue;
              }
              if (titles.erase(it->first)) {
                settle_recovery(it->first, false, "Native page is closed", Json::object{});
                after.push_back(Json{{"event", "page-closed"}, {"pageId", it->first}});
              }
              it = page_context.erase(it);
            }
          }
        } else if (action == "addCookies") {
          const int context = static_cast<int>(params.at("contextId").as_int());
          const auto& cookies = params.at("cookies");
          if (!context_jar.contains(context)) {
            ok = false;
            error = "Native browser context is closed or unknown";
          } else if (!cookies.is_array()) {
            ok = false;
            error = "Cookies must be a list";
          } else {
            for (const auto& cookie : cookies.as_array()) {
              if (cookie.is_object() && cookie.contains("name") &&
                  cookie.at("name") == Json("__engine_exit__"))
                std::_Exit(0);
              if (const auto refused = cookie_error(cookie); !refused.empty()) {
                ok = false;
                error = refused;
                break;
              }
            }
            if (ok) {
              const auto& jar = context_jar.at(context);
              for (const auto& cookie : cookies.as_array()) {
                const auto text = [&](const char* key) {
                  return cookie.contains(key) ? cookie.at(key).as_string() : std::string();
                };
                jars[jar][text("name") + "|" + text("domain") + "|" + text("path")] = cookie;
              }
              save_jar(jar);
            }
          }
        } else if (action == "closePage") {
          // As the engine does, a closed page is reported as page-closed.
          const int closing = static_cast<int>(params.at("pageId").as_int());
          if (titles.erase(closing)) {
            settle_recovery(closing, false, "Native page is closed", Json::object{});
            after.push_back(Json{{"event", "page-closed"}, {"pageId", closing}});
          }
          page_context.erase(closing);
        } else if (action == "pages") {
          Json::array listed;
          for (const auto& [known, unused] : titles) {
            (void)unused;
            listed.push_back(Json{{"pageId", known}});
          }
          result = Json{{"pages", std::move(listed)}};
        }
      } else if (command == "navigate" || command == "navigateFrame") {
        const auto url = request.at("url").as_string();
        if (url.find("unresolved") != std::string::npos && host_events && !old_engine) {
          host_event(page, Json{{"event", "loading"},
                                {"loading", true},
                                {"canGoBack", false},
                                {"canGoForward", false}});
          urls[page] = url;
          packet(Json{{"type", "navigation"}, {"pageId", page}, {"url", url}});
          host_event(page, Json{{"event", "loaderror"},
                                {"code", -105},
                                {"name", "ERR_NAME_NOT_RESOLVED"},
                                {"url", url}});
          host_event(page, Json{{"event", "loading"},
                                {"loading", false},
                                {"canGoBack", true},
                                {"canGoForward", false}});
          ok = false;
          error = "net::ERR_NAME_NOT_RESOLVED";
        } else if (url.find("/selfsigned") != std::string::npos && host_events && !old_engine &&
                   !accepted.contains(std::to_string(page_context[page]) + " " + origin_of(url))) {
          urls[page] = url;
          refused[page] = origin_of(url);
          host_event(page, Json{{"event", "loaderror"},
                                {"code", -202},
                                {"name", "ERR_CERT_AUTHORITY_INVALID"},
                                {"url", url},
                                {"origin", origin_of(url)},
                                {"certificate", fake_certificate(false)},
                                {"acceptable", url.starts_with("https://localhost")}});
          ok = false;
          error = "net::ERR_CERT_AUTHORITY_INVALID";
        } else if (url.find("fail") != std::string::npos) {
          ok = false;
          error = "net::ERR_NAME_NOT_RESOLVED";
        } else {
          urls[page] = url;
          titles[page] = "Title of " + url;
          reset_dialogs(page, after_dialogs);
          // A navigation drops a file chooser, as the engine's reset does.
          for (auto it = held.begin(); it != held.end();) {
            if (it->second.page != page || it->second.opened.at("kind") != Json("file")) {
              ++it;
              continue;
            }
            host_event(page, Json{{"event", "prompt"},
                                  {"id", it->first},
                                  {"kind", "file"},
                                  {"state", "closed"},
                                  {"reason", "reset"}});
            it = held.erase(it);
          }
          for (auto& [on, closed] : after_dialogs) dialog_event(on, closed);
          after_dialogs.clear();
          if (host_events) {
            host_event(page, Json{{"event", "loading"},
                                  {"loading", true},
                                  {"canGoBack", false},
                                  {"canGoForward", false}});
            host_event(page, Json{{"event", "progress"}, {"progress", 0.5}});
          }
          packet(Json{{"type", "navigation"}, {"pageId", page}, {"url", url}});
          const bool selfsigned = url.find("/selfsigned") != std::string::npos;
          const bool shows = selfsigned || url.find("/certified") != std::string::npos;
          if (host_events && !old_engine && (shows || certified.erase(page) > 0)) {
            if (shows) certified.insert(page);
            host_event(page, Json{{"event", "certificate"},
                                  {"origin", origin_of(url)},
                                  {"certificate", shows ? fake_certificate(!selfsigned) : Json{}},
                                  {"connection", shows ? Json{{"protocol", "TLS 1.3"}} : Json{}}});
          }
          if (url.ends_with("/auth") || url.ends_with("/auth-agent")) {
            if (host_events && person[page]) {
              const auto engine_id = std::to_string(++prompt_sequence);
              Json opened{{"event", "prompt"},
                          {"id", engine_id},
                          {"state", "opened"},
                          {"kind", "auth"},
                          {"url", url},
                          {"proxy", false},
                          {"host", "fake.test"},
                          {"port", 443},
                          {"realm", "Fake"},
                          {"scheme", "basic"},
                          {"agentCredentials", url.ends_with("/auth-agent")}};
              held[engine_id] = Held{page, opened};
              after_host.emplace_back(page, std::move(opened));
            }
          } else if (url.ends_with("/download") || url.ends_with("/download-slow")) {
            const auto download_id = "download-" + std::to_string(++download_sequence);
            if (url.ends_with("/download-slow")) slow_downloads.insert(download_id);
            download_event(page, Json{{"event", "created"},
                                      {"id", download_id},
                                      {"pageId", page},
                                      {"url", url},
                                      {"suggestedFilename", "report.pdf"},
                                      {"mimeType", "application/pdf"},
                                      {"totalBytes", 3},
                                      {"failure", Json{}}});
          }
          if (host_events) {
            host_event(page, Json{{"event", "title"}, {"title", titles[page]}});
            host_event(page, Json{{"event", "progress"}, {"progress", 1.0}});
            host_event(page, Json{{"event", "loading"},
                                  {"loading", false},
                                  {"canGoBack", true},
                                  {"canGoForward", false}});
          }
        }
      } else if (command == "historyBack" || command == "historyForward" || command == "reload") {
        // History is not modelled: the page stays where it is.
      } else if (command == "devtools") {
        const auto& params = request.at("params");
        if (request.at("method").as_string() == "Runtime.evaluate" &&
            params.at("expression").as_string() == "document.title")
          result = Json{{"result", Json{{"type", "string"}, {"value", titles[page]}}}};
      } else if (command == "evaluate" &&
                 request.at("expression").as_string().find("__suitecutRun") != std::string::npos) {
        result = Json{{"result", scripts[page].step(request.at("expression").as_string())}};
      } else if (command == "evaluate") {
        const auto expression = request.at("expression").as_string();
        if (expression.starts_with("slow:")) {
          const auto delay = std::chrono::milliseconds(std::atoll(expression.c_str() + 5));
          slow.emplace_back([id, delay] {
            std::this_thread::sleep_for(delay);
            respond(id, true, "", Json{{"result", Json{{"type", "string"}, {"value", "slow"}}}});
          });
          continue;
        }
        if (expression == "exit") std::_Exit(0);
        if (expression == "crash" || expression == "crash:late" || expression == "crash:loading") {
          // crash:loading: a load starts, and the renderer dies in it.
          if (expression == "crash:loading" && host_events)
            host_event(page, Json{{"event", "loading"},
                                  {"loading", true},
                                  {"canGoBack", true},
                                  {"canGoForward", false}});
          crashed.insert(page);
          if (expression == "crash:late") crash_late.insert(page);
        }
        if (expression.starts_with("activity:") || expression == "typed") {
          activity[page].clear();
          for (const auto* key : {"audible", "capturing", "edited"})
            if (expression.find(key) != std::string::npos) activity[page].insert(key);
          if (expression == "typed") {
            activity[page].insert("edited");
            auto event = activity_of(activity[page]);
            event["event"] = "activity";
            after_host.emplace_back(page, std::move(event));
          }
        }
        if (expression == "sleep:slowly") sleep_slowly = true;
        if (expression == "recovery:hangs") hang_next.insert(page);
        if (expression == "loaderror:bare" && host_events) {
          // A loaderror with only an unnamed code, and one with nothing.
          after_host.emplace_back(page, Json{{"event", "loaderror"}, {"code", -999}, {"name", ""}});
        }
        if (expression == "loaderror:empty" && host_events)
          after_host.emplace_back(page, Json{{"event", "loaderror"}});
        if (expression == "stray") {
          // Crash, recovery and load-error packets for a page nobody has.
          packet(Json{{"type", "pagecrash"}, {"pageId", 9999}, {"error", "x"}, {"sequence", 1}});
          packet(Json{{"type", "pagerecovered"}, {"pageId", 9999}, {"rendererGeneration", 2}});
          host_event(9999, Json{{"event", "loaderror"}, {"code", -105}});
        }
        if (expression == "popup" || expression == "popup-close-self") {
          const int popup = ++next_page;
          titles[popup] = "";
          page_context[popup] = page_context.contains(page) ? page_context.at(page) : 1;
          after.push_back(Json{{"event", "page-created"},
                               {"pageId", popup},
                               {"openerId", page},
                               {"popup", Json{{"disposition", "popup"},
                                              {"userGesture", true},
                                              {"width", 420},
                                              {"height", 300}}}});
          if (expression == "popup-close-self") {
            titles.erase(page);
            page_context.erase(page);
            after.push_back(Json{{"event", "page-closed"}, {"pageId", page}});
          }
        } else if (expression == "close-self") {
          titles.erase(page);
          after.push_back(Json{{"event", "page-closed"}, {"pageId", page}});
        } else if (expression.starts_with("dialog:")) {
          const auto rest = expression.substr(7);
          const auto colon = rest.find(':');
          const auto type = rest.substr(0, colon);
          const auto message = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
          if (subscribed[page]) {
            const auto dialog_id = std::to_string(++dialog_sequence);
            Json opened{{"id", dialog_id},
                        {"type", type},
                        {"url", "https://fake.test/"},
                        {"message", message},
                        {"defaultValue", type == "prompt" ? "default" : ""},
                        {"state", "opened"}};
            dialogs[dialog_id] = {page, opened};
            after_dialogs.emplace_back(page, std::move(opened));
          }
        } else if (expression.starts_with("cursor:") && host_events) {
          after_host.emplace_back(page,
                                  Json{{"event", "cursor"}, {"cursor", expression.substr(7)}});
        } else if (host_events &&
                   (expression.starts_with("file:") || expression.starts_with("permission:") ||
                    expression.starts_with("auth") || expression == "certificate")) {
          if (person[page]) {
            const auto engine_id = std::to_string(++prompt_sequence);
            Json opened{{"event", "prompt"}, {"id", engine_id}, {"state", "opened"}};
            if (expression.starts_with("file:")) {
              opened["kind"] = "file";
              opened["mode"] = expression.substr(5);
              opened["title"] = "";
              opened["defaultPath"] = "";
              opened["accept"] = Json::array{".txt"};
            } else if (expression.starts_with("permission:")) {
              opened["kind"] = "permission";
              opened["origin"] = "https://fake.test";
              opened["permissions"] = Json::array{expression.substr(11)};
            } else if (expression.starts_with("auth")) {
              opened["kind"] = "auth";
              opened["url"] = "https://fake.test/private";
              opened["proxy"] = false;
              opened["host"] = "fake.test";
              opened["port"] = 443;
              opened["realm"] = "Fake";
              opened["scheme"] = "basic";
              opened["agentCredentials"] = expression == "auth:agent";
            } else {
              opened["kind"] = "certificate";
              opened["host"] = "fake.test";
              opened["port"] = 443;
              opened["proxy"] = false;
              opened["certificates"] = Json::array{Json{{"index", 0},
                                                        {"subject", "Person"},
                                                        {"issuer", "Fake CA"},
                                                        {"validFrom", 0},
                                                        {"expires", 4102444800000.0}}};
            }
            held[engine_id] = Held{page, opened};
            after_host.emplace_back(page, std::move(opened));
          }
        } else if (expression == "download") {
          download_event(page, Json{{"event", "created"},
                                    {"id", "download-" + std::to_string(++download_sequence)},
                                    {"pageId", page},
                                    {"url", "https://fake.test/report.pdf"},
                                    {"suggestedFilename", "report.pdf"},
                                    {"mimeType", "application/pdf"},
                                    {"totalBytes", 3},
                                    {"failure", Json{}}});
        } else if (expression == "ime" && host_events) {
          after_host.emplace_back(page,
                                  Json{{"event", "ime"},
                                       {"range", Json::array{0, 3}},
                                       {"bounds", Json::array{Json(Json::array{10, 20, 30, 40})}}});
        }
        result = Json{{"result", Json{{"type", "number"}, {"value", 42}}}};
      } else if (command == "artifact") {
        result = Json{{"data", "iVBORw0KGgo="}};
      } else if (command == "viewport") {
        // As the engine: the size may be left out when a scale is given.
        auto& size = viewports.try_emplace(page, width, height).first->second;
        if (request.contains("width"))
          size = {static_cast<int>(request.at("width").as_int()),
                  static_cast<int>(request.at("height").as_int())};
        if (request.contains("scale")) scales[page] = request.at("scale").as_double();
        result = Json{{"width", size.first},
                      {"height", size.second},
                      {"scale", scales.contains(page) ? scales[page] : double(scale)}};
        frames_for = page;
      } else if (command == "surfaceOutput" && layer_pages.contains(page) &&
                 request.contains("port") && request.at("port").is_string()) {
        ok = false;
        error = "Native layer pages have no offscreen frames; attach a layer view";
      } else if (command == "layerView") {
        const auto action = request.at("action").as_string();
        if (!layer_pages.contains(page)) {
          ok = false;
          error = "Native page is not a layer page";
        } else if (action == "attach" || action == "place") {
          const auto& rect = request.contains("screenRect") ? request.at("screenRect") : Json{};
          if (!rect.is_object() || !rect.contains("width") || !rect.contains("height")) {
            ok = false;
            error = "A layer view's screenRect has x, y, width and height";
          } else if (action == "place" && !layer_attached.contains(page)) {
            ok = false;
            error = "The page has no layer view";
          } else {
            const int w = static_cast<int>(std::lround(rect.at("width").as_double()));
            const int h = static_cast<int>(std::lround(rect.at("height").as_double()));
            viewports[page] = {w, h};
            result = Json{{"width", w}, {"height", h}, {"scale", 2.0}};
            if (action == "attach") {
              layer_attached.insert(page);
              result["contextId"] = "4000000001";
            }
          }
        } else if (action == "visible" || action == "detach") {
          if (!layer_attached.contains(page)) {
            ok = action == "detach";
            if (!ok) error = "The page has no layer view";
          }
          if (action == "detach") layer_attached.erase(page);
        } else {
          ok = false;
          error = "A layerView action is attach, place, visible, detach or describe";
        }
      } else if (command == "surfaceOutput") {
        if (request.contains("port") && request.at("port").is_string()) {
          outputs[page] = request.at("port").as_string();
          if (request.contains("format") && request.at("format") == Json("bgra"))
            bgra.insert(page);
          else
            bgra.erase(page);
        } else {
          outputs.erase(page);
        }
        frames_for = page;
      } else if (command == "dialog") {
        const auto action = request.at("action").as_string();
        if (action == "subscribe") {
          subscribed[page] = request.at("enabled").as_bool();
          // As the engine: unsubscribing dismisses what is held, unreported.
          if (!subscribed[page])
            for (auto it = dialogs.begin(); it != dialogs.end();)
              it = it->second.first == page ? dialogs.erase(it) : std::next(it);
        } else if (action == "answer") {
          const auto found = dialogs.find(request.at("dialogId").as_string());
          if (found == dialogs.end() || found->second.first != page) {
            ok = false;
            error = "Dialog is already handled or was canceled";
          } else {
            auto closed = found->second.second;
            closed["state"] = "closed";
            after_dialogs.emplace_back(page, std::move(closed));
            dialogs.erase(found);
          }
        } else {
          ok = false;
          error = "Invalid native dialog command";
        }
      } else if (command == "host") {
        const auto action = request.at("action").as_string();
        if (!host_events) {
          ok = false;
          error = "Unexpected session-fake command: host";
        } else if (action == "prompts") {
          person[page] = request.at("enabled").as_bool();
          // As the engine: unsubscribing answers each held prompt by policy.
          if (!person[page])
            for (auto it = held.begin(); it != held.end();) {
              if (it->second.page != page) {
                ++it;
                continue;
              }
              after_host.emplace_back(page, Json{{"event", "prompt"},
                                                 {"id", it->first},
                                                 {"kind", it->second.opened.at("kind")},
                                                 {"state", "closed"},
                                                 {"reason", "policy"}});
              it = held.erase(it);
            }
        } else if (action == "answer") {
          const auto found = held.find(request.at("prompt").as_string());
          const auto& answer = request.at("answer");
          if (found == held.end() || found->second.page != page) {
            ok = false;
            error = "The prompt was answered or has closed";
          } else if (found->second.opened.at("kind") == Json("auth") &&
                     !answer.contains("policy") && !answer.contains("cancel") &&
                     (!answer.contains("password") || !answer.at("password").is_string())) {
            ok = false;
            error = "An authentication answer has username and password, or cancel";
          } else {
            const bool policy = answer.contains("policy");
            after_host.emplace_back(page, Json{{"event", "prompt"},
                                               {"id", found->first},
                                               {"kind", found->second.opened.at("kind")},
                                               {"state", "closed"},
                                               {"reason", policy ? "policy" : "answered"}});
            held.erase(found);
          }
        } else if (action == "zoom") {
          // Chrome's steps around 100%, as the engine's CEF zoom commands.
          static const std::vector<double> steps{0.25, 0.33, 0.5,  0.67, 0.75, 0.8, 0.9, 1, 1.1,
                                                 1.25, 1.5,  1.75, 2,    2.5,  3,   4,   5};
          double& zoom = zooms.try_emplace(page, 1.0).first->second;
          const auto how = request.at("zoom").as_string();
          if (how == "in") {
            for (const auto step : steps)
              if (step > zoom + 1e-9) {
                zoom = step;
                break;
              }
          } else if (how == "out") {
            for (auto step = steps.rbegin(); step != steps.rend(); ++step)
              if (*step < zoom - 1e-9) {
                zoom = *step;
                break;
              }
          } else if (how == "reset") {
            zoom = 1;
          } else if (how == "set") {
            zoom = request.at("factor").as_double();
          }
          result = Json{{"factor", zoom}};
        } else if (action == "find") {
          // Three matches; next and previous move the active one round.
          const auto op = request.at("op").as_string();
          if (op == "start") {
            finding[page] = request.at("text").as_string();
            found_active[page] = 1;
          } else if (op == "stop") {
            finding.erase(page);
          } else if (!finding.contains(page)) {
            ok = false;
            error = "Nothing is being found: start first";
          } else {
            found_active[page] = (found_active[page] + (op == "next" ? 0 : 1)) % 3 + 1;
          }
          if (ok && op != "stop")
            after_host.emplace_back(
                page, Json{{"event", "find"},
                           {"text", finding[page]},
                           {"matches", 3},
                           {"active", found_active[page]},
                           {"final", true},
                           {"rect", Json::array{Json(10), Json(20), Json(30), Json(12)}}});
        } else if (action == "menus") {
          menus[page] = request.at("enabled").as_bool();
        } else if (action == "menu") {
          if (!open_menus[page] || request.at("menu") != Json(open_menus[page])) {
            ok = false;
            error = "That menu is no longer open";
          } else {
            open_menus[page] = 0;
          }
        } else if (action == "certificate" && !old_engine) {
          if (!refused.contains(page) || request.at("origin") != Json(refused[page]) ||
              request.at("sha256") != Json("bb22")) {
            ok = false;
            error = "This page was not refused that certificate for that origin";
          } else if (!refused[page].starts_with("https://localhost")) {
            ok = false;
            error = "Only a loopback server's certificate can be accepted";
          } else {
            accepted.insert(std::to_string(page_context[page]) + " " + refused[page]);
          }
        } else if (action == "activity" && !old_engine) {
          result = activity_of(activity[page]);
        } else if (action == "sleep" && !old_engine) {
          if (std::exchange(sleep_slowly, false))
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
          if (!activity[page].empty()) {
            result = Json{{"sleeping", false}, {"reason", "it is " + *activity[page].begin()}};
          } else {
            crashed.insert(page);
            host_event(page, Json{{"event", "sleeping"}});
            result = Json{{"sleeping", true}, {"title", titles[page]}};
          }
        } else if (action == "mute" && !old_engine) {
          // The real engine takes it for a page whose renderer is gone too.
        } else if (action != "stop" && action != "ime" && action != "edit") {
          ok = false;
          error =
              "A host command is stop, ime, edit, prompts, answer, zoom, find, menu, certificate, "
              "activity, sleep or mute";
        } else if (action == "stop") {
          settle_recovery(page, false, "Native renderer recovery was stopped", Json::object{});
          after_host.emplace_back(page, Json{{"event", "loading"},
                                             {"loading", false},
                                             {"canGoBack", true},
                                             {"canGoForward", false}});
        }
      } else if (command == "form") {
        // setInputFiles takes the files as named; the log shows which.
        if (request.at("action") != Json("setInputFiles")) {
          ok = false;
          error = "Unsupported native form action";
        }
      } else if (command == "download") {
        // path says where it settled; saveAs writes the file where asked;
        // cancel succeeds.
        const auto action = request.at("action").as_string();
        const auto download_id =
            request.contains("downloadId") ? request.at("downloadId").as_string() : "";
        if (action == "path" && canceled_downloads.contains(download_id)) {
          ok = false;
          error = "canceled";
        } else if (action == "path" && slow_downloads.contains(download_id)) {
          // Still downloading: the engine's wait ends without it, as it does
          // within its longest command.
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
          ok = false;
          error = "Native operation timed out";
        } else if (action == "path") {
          result = Json{{"path", "/fake/download"}};
        } else if (action == "cancel") {
          // A download that had completed stays completed.
          if (slow_downloads.erase(download_id)) canceled_downloads.insert(download_id);
        } else if (action == "failure") {
          result = Json{
              {"failure", canceled_downloads.contains(download_id) ? Json("canceled") : Json()}};
        } else if (action == "saveAs") {
          std::ofstream saved(request.at("path").as_string(), std::ios::binary);
          saved << "pdf";
          if (!saved) {
            ok = false;
            error = "Native download could not be saved";
          }
        } else if (action != "cancel") {
          ok = false;
          error = "Unsupported native download action";
        }
      } else if (command == "input") {
        // A key named Fail fails, as a key the engine does not know. A right
        // press on a page whose host takes menus opens its context menu.
        if (request.contains("key") && request.at("key") == Json("Fail")) {
          ok = false;
          error = "Unknown key: Fail";
        } else if (host_events && menus[page] && request.at("action") == Json("down") &&
                   request.contains("button") && request.at("button") == Json("right")) {
          open_menus[page] = ++menu_sequence;
          after_host.emplace_back(
              page,
              Json{{"event", "menu"},
                   {"menu", menu_sequence},
                   {"state", "opened"},
                   {"kind", "context"},
                   {"x", 30},
                   {"y", 40},
                   {"items",
                    Json::array{Json{
                        {"type", "command"}, {"id", 100}, {"label", "Back"}, {"enabled", true}}}},
                   {"context", Json{{"editable", false}}}});
        }
      } else if (command != "viewport" && command != "surfaceOutput" && command != "screen" &&
                 command != "frameSubscription" && command != "bringToFront" &&
                 command != "cancel") {
        ok = false;
        error = "Unexpected session-fake command: " + command;
      }
      respond(id, ok, error, result);
      // The engine reports a crash once, whenever the renderer dies.
      if ((command == "evaluate" && (request.at("expression") == Json("crash") ||
                                     request.at("expression") == Json("crash:loading"))) ||
          report_crash)
        packet(Json{{"type", "pagecrash"},
                    {"pageId", page},
                    {"error", "Browser renderer terminated"},
                    {"sequence", 1}});
#ifdef __APPLE__
      if (frames_for && outputs.contains(frames_for)) {
        const auto size =
            viewports.contains(frames_for) ? viewports[frames_for] : std::pair{width, height};
        const double ratio = scales.contains(frames_for) ? scales[frames_for] : double(scale);
        send_frames(outputs[frames_for], static_cast<int>(std::ceil(size.first * ratio)),
                    static_cast<int>(std::ceil(size.second * ratio)), bgra.contains(frames_for));
      }
#endif
      if (child_ready) ready(child_ready);
      for (const auto& event : after) context_event(event);
      for (const auto& [on, dialog] : after_dialogs) dialog_event(on, dialog);
      for (const auto& [on, event] : after_host) host_event(on, event);
    }
    for (auto& thread : slow) thread.join();
    return 0;
  } catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
  }
}
