// SPDX-License-Identifier: MIT
// Hidden background pages against the real engine (`hide_background_pages`,
// page/visibility.cc): a page nothing needs hides once the 30 s grace after
// its last command ends, as Chrome hides a background tab, so its document
// turns `hidden` and requestAnimationFrame stops. A command shows it again
// before it runs: a screenshot taken from a hidden page wakes it and captures
// what the page drew while hidden, not the last frame before it hid. A frame
// subscriber keeps its page drawn for as long as it is subscribed, and the
// page hides once the grace after it unsubscribes ends. Subscribing to a
// hidden page shows it and delivers a frame at once, though nothing on the
// page changed. Without the option no page ever hides.
//
// Each page logs its own visibilitychange events and counts its animation
// frames, so the checks read what Chromium did without a command that would
// wake the page first. Waits overlap across pages: about 80 s in all.
//
// This is the case cpp.hidden-pages of tests/cef.
//
// usage: suitecut-native-cef_hidden_pages ENGINE OUT_DIR
// Writes OUT_DIR/results.json and OUT_DIR/hidden-capture.png.
#include "suitecut/browser.hpp"
#include "suitecut/image.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
using suitecut::Json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
// The engine's grace after a page's last command (page/source.h, KeepLive)
// and how long after it a page is sure to be hidden: the check runs 10 ms
// after the grace, and once more 5 s later for a page still needed.
constexpr auto kGrace = 30s;
constexpr auto kHidden = kGrace + 6s;

// Red until the page first hides, then blue: a capture of a page that hid
// shows blue only if the engine painted it again after waking it.
const std::string kPage =
    "data:text/html,%3Ctitle%3Ehidden%20pages%3C/title%3E"
    "%3Cbody%20style='margin:0;height:100vh;background:rgb(255,0,0)'%3E%3Cscript%3E"
    "window.visibility=[];window.rafs=0;"
    "document.addEventListener('visibilitychange',()=%3E{"
    "visibility.push({state:document.visibilityState,at:performance.now(),rafs:rafs});"
    "if(document.hidden)document.body.style.background='rgb(0,0,255)'});"
    "(function tick(){rafs++;requestAnimationFrame(tick)})();"
    "%3C/script%3E";

Json report{{"ok", false}, {"checks", Json::array{}}};
void check(bool condition, const std::string& what) {
  report["checks"].as_array().push_back(Json{{"check", what}, {"ok", condition}});
  if (!condition) throw std::runtime_error("Failed: " + what);
}

suitecut::Browser launch(const std::string& engine, bool hide) {
  suitecut::LaunchOptions options;
  options.executable = engine;
  options.width = 640;
  options.height = 480;
  options.hide_background_pages = hide;
  return suitecut::Browser::launch(options);
}

suitecut::Page open(suitecut::Browser& browser) {
  auto page = browser.new_page();
  page.set_timeout(15s);
  page.navigate(kPage);
  return page;
}

// The page's visibility log and animation frame count. This is a command, so
// it shows the page if it was hidden: the log then ends with `visible`.
struct Log {
  Json events;
  double rafs = 0, now = 0;
};
Log read_log(const suitecut::Page& page) {
  const auto json = Json::parse(
      page.evaluate("JSON.stringify({events:visibility,rafs:rafs,now:performance.now()})")
          .as_string());
  return {json.at("events"), json.at("rafs").as_double(), json.at("now").as_double()};
}
std::size_t count(const Log& log) { return log.events.as_array().size(); }
std::string state(const Log& log, std::size_t index) {
  return log.events.as_array().at(index).at("state").as_string();
}
double field(const Log& log, std::size_t index, const char* name) {
  return log.events.as_array().at(index).at(name).as_double();
}

// Waits `span` while taking every packet off the transport, so a frame
// subscriber's frames never pile up. Returns frames seen per page.
std::map<int, int> drain(suitecut::Browser& browser, std::chrono::milliseconds span) {
  std::map<int, int> frames;
  const auto end = std::chrono::steady_clock::now() + span;
  while (std::chrono::steady_clock::now() < end) {
    const auto event = browser.transport()->poll(100ms);
    if (!event) continue;
    const auto header = Json::parse(event->header);
    if (header.contains("type") && header.at("type") == Json("frame") &&
        header.contains("pageId") && !event->payload.empty())
      ++frames[static_cast<int>(header.at("pageId").as_int())];
  }
  return frames;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const auto out = fs::absolute(argv[2]);
  fs::create_directories(out);
  try {
    auto hiding = launch(argv[1], true);
    auto drawing = launch(argv[1], false);
    auto idle = open(hiding);
    auto watched = open(hiding);
    auto control = open(drawing);
    watched.subscribe_frames(true);
    // The idle page's last command before the wait: its grace starts here.
    const double idle_start = read_log(idle).now;

    // Phase 1: the idle page hides; the watched page and the page of a
    // browser without the option keep drawing.
    const auto frames = drain(hiding, kHidden);

    // A screenshot is the first command the idle page has had since it hid.
    const auto png = idle.screenshot(Json{{"format", "png"}});
    std::ofstream(out / "hidden-capture.png", std::ios::binary)
        .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    const auto image = suitecut::decode_png(png);
    check(image.width == 640 && image.height == 480,
          "a screenshot of a hidden page has the viewport's size");
    const auto pixel = (static_cast<std::size_t>(image.height / 2) * image.width + image.width / 2) * 4;
    const int red = image.rgba.at(pixel), green = image.rgba.at(pixel + 1),
              blue = image.rgba.at(pixel + 2);
    report["hiddenCapturePixel"] = Json::array{red, green, blue};
    check(blue > 230 && red < 25 && green < 25,
          "it shows what the page drew while hidden, painted after waking it");

    auto log = read_log(idle);
    report["idle"] = log.events;
    check(count(log) == 2 && state(log, 0) == "hidden" && state(log, 1) == "visible",
          "a page nothing needs hid, and the screenshot showed it again");
    const double hid_after = field(log, 0, "at") - idle_start;
    report["idleHidAfterMs"] = hid_after;
    check(hid_after >= 29000 && hid_after <= 36000,
          "it hid once the 30 s grace after its last command ended");
    check(field(log, 1, "rafs") - field(log, 0, "rafs") <= 1,
          "no animation frame ran while it was hidden");

    log = read_log(watched);
    report["watched"] = log.events;
    report["watchedFrames"] = frames.contains(watched.id()) ? frames.at(watched.id()) : 0;
    check(count(log) == 0, "a page with a frame subscriber did not hide");
    check(log.rafs >= 600, "and its animation frames kept running");
    check(frames.contains(watched.id()) && frames.at(watched.id()) > 0,
          "and its subscriber received frames");

    log = read_log(control);
    report["control"] = log.events;
    check(count(log) == 0, "without hide_background_pages a page nothing needs does not hide");
    check(log.rafs >= 600, "and its animation frames keep running");

    // Phase 2: the watched page unsubscribes, and hides after its grace. The
    // idle page, woken by the reads above, hides again.
    watched.subscribe_frames(false);
    const double watched_start = read_log(watched).now;
    (void)drain(hiding, kHidden);

    log = read_log(watched);
    report["unsubscribed"] = log.events;
    check(count(log) == 2 && state(log, 0) == "hidden" && state(log, 1) == "visible",
          "a page hides once its frame subscriber leaves and the grace ends");
    check(field(log, 0, "at") - watched_start >= 29000,
          "not before the grace after unsubscribing ended");

    // A viewer arriving at a hidden page gets a frame at once, though the
    // page has not changed since it hid.
    idle.subscribe_frames(true);
    const auto first = drain(hiding, 2s);
    idle.subscribe_frames(false);
    check(first.contains(idle.id()) && first.at(idle.id()) > 0,
          "subscribing to a hidden page shows it and delivers a frame at once");
    log = read_log(idle);
    report["resubscribed"] = log.events;
    check(count(log) == 4 && state(log, 2) == "hidden" && state(log, 3) == "visible",
          "that page had hidden again and the subscription showed it");

    hiding.close();
    drawing.close();
    report["ok"] = true;
  } catch (const std::exception& error) {
    report["error"] = error.what();
  }
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << report.dump() << '\n';
  return report.at("ok") == Json(true) ? 0 : 1;
}
