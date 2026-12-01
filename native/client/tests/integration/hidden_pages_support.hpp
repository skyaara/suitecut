// SPDX-License-Identifier: MIT
// Shared by the hidden-page cases (cef_hidden_pages.cpp, cef_hidden_media.cpp):
// fixture pages that log their own visibility, and a transport pump that
// records frames and dialogs per page while a case waits.
#pragma once
#include "suitecut/browser.hpp"
#include <cctype>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace hidden_pages {
using suitecut::Json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// The engine's grace after a page's last command (page/source.h, KeepLive)
// and how long after it a page is sure to be hidden: the check runs 10 ms
// after the grace, and once more 5 s later for a page still needed.
constexpr auto kGrace = 30s;
constexpr auto kHidden = kGrace + 6s;

inline std::string encode(const std::string& text) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

// A page that logs every visibilitychange with the animation frames and
// 100 ms interval ticks seen so far, records its state at load, and turns
// blue when it first hides: a capture or frame of it after that shows blue
// only if the engine painted it again after waking it. `#paint` turns it
// green, for input-to-paint. `extra` runs after the logger; it may set
// `window.onHidden`.
// `window.extraLog`, if set, returns more fields for each logged event.
inline std::string page_html(const std::string& title, const std::string& extra = "",
                             const std::string& body = "") {
  return
      "<!doctype html><title>" + title +
      "</title><body style=\"margin:0;background:rgb(255,0,0)\">"
      "<h1>Hidden page proof</h1>"
      "<button id=paint onclick=\"document.body.style.background='rgb(0,255,0)';clicks++\">"
      "Paint</button><input id=text aria-label=Text>" +
      body +
      "<script>"
      "window.visibility=[];window.rafs=0;window.ticks=0;window.clicks=0;"
      "window.initialState=document.visibilityState;window.loadedAt=performance.now();"
      "document.addEventListener('visibilitychange',()=>{"
      "visibility.push(Object.assign({state:document.visibilityState,at:performance.now(),"
      "rafs:rafs,ticks:ticks},window.extraLog?extraLog():{}));"
      "if(document.hidden){document.body.style.background='rgb(0,0,255)';"
      "if(window.onHidden)onHidden()}});"
      "(function tick(){rafs++;requestAnimationFrame(tick)})();"
      "setInterval(()=>ticks++,100);" +
      extra + "</script>";
}
inline std::string page_url(const std::string& title, const std::string& extra = "",
                            const std::string& body = "") {
  return "data:text/html," + encode(page_html(title, extra, body));
}

// The page's own record. Reading it is a command, so it shows a hidden
// page: the log then ends with `visible`.
struct Log {
  Json events;
  Json page;
  std::size_t count() const { return events.as_array().size(); }
  std::string state(std::size_t i) const { return events.as_array().at(i).at("state").as_string(); }
  double at(std::size_t i, const char* field) const {
    return events.as_array().at(i).at(field).as_double();
  }
  double number(const char* field) const { return page.at(field).as_double(); }
};
inline Log read_log(const suitecut::Page& page, const std::string& more = "") {
  const auto json = Json::parse(
      page.evaluate("JSON.stringify({events:visibility,page:{rafs:rafs,ticks:ticks,clicks:clicks,"
                    "now:performance.now(),loadedAt:loadedAt,initialState:initialState,"
                    "state:document.visibilityState,title:document.title" +
                    more + "}})")
          .as_string());
  return {json.at("events"), json.at("page")};
}
// True when the log's events are exactly these states, in order.
inline bool states(const Log& log, const std::vector<std::string>& expected) {
  if (log.count() != expected.size()) return false;
  for (std::size_t i = 0; i < expected.size(); ++i)
    if (log.state(i) != expected[i]) return false;
  return true;
}

struct Rgb {
  int r = 0, g = 0, b = 0;
};
inline bool is_blue(Rgb c) { return c.b > 200 && c.r < 60 && c.g < 60; }
inline bool is_green(Rgb c) { return c.g > 200 && c.r < 60 && c.b < 60; }
inline bool is_red(Rgb c) { return c.r > 200 && c.g < 60 && c.b < 60; }

// The pixel in the middle of a frame packet, in BGRA or limited-range BT.709 I420.
inline std::optional<Rgb> frame_center(const Json& header, const std::vector<std::uint8_t>& data) {
  if (!header.contains("width") || !header.contains("height")) return std::nullopt;
  const auto w = static_cast<std::size_t>(header.at("width").as_int());
  const auto h = static_cast<std::size_t>(header.at("height").as_int());
  const auto x = w / 2, y = h / 2;
  const auto format =
      header.contains("pixelFormat") ? header.at("pixelFormat").as_string() : std::string("bgra");
  const auto clamp = [](double v) { return static_cast<int>(v < 0 ? 0 : v > 255 ? 255 : v); };
  if (format == "bgra") {
    const auto at = (y * w + x) * 4;
    if (data.size() < at + 4) return std::nullopt;
    return Rgb{data[at + 2], data[at + 1], data[at]};
  }
  if (format == "i420") {
    const auto y_size = w * h, chroma = (w / 2) * (h / 2);
    if (data.size() < y_size + 2 * chroma) return std::nullopt;
    const double Y = data[y * w + x] - 16.0;
    const auto c = (y / 2) * (w / 2) + x / 2;
    const double U = data[y_size + c] - 128.0, V = data[y_size + chroma + c] - 128.0;
    return Rgb{clamp(1.164 * Y + 1.793 * V), clamp(1.164 * Y - 0.213 * U - 0.533 * V),
               clamp(1.164 * Y + 2.112 * U)};
  }
  return std::nullopt;
}

struct Frame {
  Clock::time_point at;
  std::optional<Rgb> center;
};
struct Seen {
  std::vector<Frame> frames;
  std::vector<Json> dialogs;
};

// Takes every packet off a browser's transport, recording frames and
// dialogs per page, so a frame subscriber's frames never pile up.
class Pump {
 public:
  explicit Pump(suitecut::Browser& browser) : browser_(browser) {}
  // Pumps for `span`, or until `done` holds.
  void run(std::chrono::milliseconds span, const std::function<bool()>& done = {}) {
    const auto end = Clock::now() + span;
    while (Clock::now() < end) {
      if (done && done()) return;
      const auto event = browser_.transport()->poll(20ms);
      if (!event) continue;
      const auto header = Json::parse(event->header);
      if (!header.contains("type") || !header.contains("pageId")) continue;
      const int page = static_cast<int>(header.at("pageId").as_int());
      const auto type = header.at("type").as_string();
      if (type == "frame" && !event->payload.empty())
        seen_[page].frames.push_back({Clock::now(), frame_center(header, event->payload)});
      else if (type == "dialog")
        seen_[page].dialogs.push_back(
            Json::parse(std::string(event->payload.begin(), event->payload.end())));
    }
  }
  Seen& of(int page) { return seen_[page]; }
  // The first frame of `page` after `since` whose center passes `test`, in
  // milliseconds from `since`; pumps for at most `limit`. Negative: none.
  double first_frame(int page, Clock::time_point since, std::chrono::milliseconds limit,
                     const std::function<bool(const Frame&)>& test) {
    const auto found = [&]() -> const Frame* {
      for (const auto& frame : seen_[page].frames)
        if (frame.at >= since && test(frame)) return &frame;
      return nullptr;
    };
    run(limit, [&] { return found() != nullptr; });
    const auto* frame = found();
    return frame ? std::chrono::duration<double, std::milli>(frame->at - since).count() : -1;
  }

 private:
  suitecut::Browser& browser_;
  std::map<int, Seen> seen_;
};

struct Report {
  Json json{{"ok", false}, {"checks", Json::array{}}, {"metrics", Json::object{}}};
  void check(bool condition, const std::string& what, const Json& detail = nullptr) {
    Json row{{"check", what}, {"ok", condition}};
    if (!condition && !detail.is_null()) row["detail"] = detail;
    json["checks"].as_array().push_back(row);
    if (!condition) throw std::runtime_error("Failed: " + what);
  }
  void metric(const std::string& name, const Json& value) { json["metrics"][name] = value; }
};
}  // namespace hidden_pages
