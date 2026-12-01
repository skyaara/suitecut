// SPDX-License-Identifier: MIT
// Hidden background pages against the real engine (`hide_background_pages`,
// page/visibility.cc). A page nothing needs hides once the 30 s grace after
// its last command ends, as Chrome hides a background tab: its document turns
// `hidden`, requestAnimationFrame stops and its timers are throttled. Every
// command shows its page again before it runs. This case checks, in one
// engine with the option and one without:
//
// - a page with no viewer hides after the grace; a new tab opened with a
//   viewer, and a page with a frame subscriber, stay drawn;
// - a tab switch (one subscriber leaves, another page gets one): the page
//   switched to delivers a fresh frame at once, never the picture from
//   before it hid, takes input and paints it; the page left hides after
//   the grace; the attach-to-frame and input-to-paint times are reported
//   beside the same times for a page that was never hidden;
// - a screenshot, a PDF and the agent's observe and act on a hidden page wake
//   it and work; scroll position, form text and timers are as they were and
//   timers run at full rate again;
// - a hidden page that navigates by itself loads its new document hidden; a
//   reload of a hidden page loads visible; closing a hidden page and closing
//   the engine with hidden pages are prompt, and a relaunched engine hides
//   its pages again;
// - a dialog a hidden page opens reaches the client, and answering it lets
//   the page go on;
// - without the option no page ever hides.
//
// Each page logs its own visibilitychange events and counts its animation
// frames, so no check wakes a page before reading what happened. Waits
// overlap across pages: two grace periods, about 90 s in all.
//
// This is the case cpp.hidden-pages of tests/cef.
//
// usage: suitecut-native-cef_hidden_pages ENGINE OUT_DIR
// Writes OUT_DIR/results.json, with the latencies under "metrics".
#include "hidden_pages_support.hpp"
#include "suitecut/agent_driver.hpp"
#include "suitecut/image.hpp"
#include "suitecut/simple_agent.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <thread>
using namespace hidden_pages;
namespace fs = std::filesystem;

namespace {
Report report;
void check(bool condition, const std::string& what, const Json& detail = nullptr) {
  report.check(condition, what, detail);
}

suitecut::Browser launch(const std::string& engine, bool hide) {
  suitecut::LaunchOptions options;
  options.executable = engine;
  options.width = 640;
  options.height = 480;
  options.hide_background_pages = hide;
  return suitecut::Browser::launch(options);
}
suitecut::Page open(suitecut::Browser& browser, const std::string& url) {
  auto page = browser.new_page();
  page.set_timeout(15s);
  page.navigate(url);
  return page;
}
double ms_since(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
bool has_page(const Json& pages, int id) {
  for (const auto& page : (pages.is_array() ? pages : pages.at("pages")).as_array())
    if ((page.is_integer() && page.as_int() == id) || (page.is_object() && page.contains("pageId") && page.at("pageId").as_int() == id) ||
        (page.is_object() && page.contains("id") && page.at("id").as_int() == id))
      return true;
  return false;
}

// Subscribes to `page`, measures how long its first frame takes and what it
// shows, then clicks #paint and measures how long until a frame shows it.
struct Switch {
  double first_ms = -1, paint_ms = -1;
  std::optional<Rgb> first;
};
Switch switch_to(suitecut::Page& page, Pump& pump) {
  Switch result;
  const auto attached = Clock::now();
  page.subscribe_frames(true);
  result.first_ms = pump.first_frame(page.id(), attached, 3000ms, [](const Frame&) { return true; });
  for (const auto& frame : pump.of(page.id()).frames)
    if (frame.at >= attached) {
      result.first = frame.center;
      break;
    }
  const auto clicked = Clock::now();
  page.locator("#paint").click();
  result.paint_ms = pump.first_frame(page.id(), clicked, 3000ms, [](const Frame& frame) {
    return frame.center && is_green(*frame.center);
  });
  return result;
}

const std::string kAgentPage = page_url("agent");
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const std::string engine = argv[1];
  const auto out = fs::absolute(argv[2]);
  fs::create_directories(out);
  try {
    auto hiding = launch(engine, true);
    auto drawing = launch(engine, false);
    auto relaunched = std::optional<suitecut::Browser>(launch(engine, true));
    Pump pump(hiding), drawn(drawing);

    // Phase A: every page opens at once, so their graces end together.
    auto idle = open(hiding, page_url("idle"));
    auto watched = open(hiding, page_url("watched"));
    auto switched = open(hiding, page_url("switched to"));
    auto pdf = open(hiding, page_url("pdf"));
    auto form = open(hiding, page_url("form", "", "<div style=\"height:4000px\"></div>"));
    // Files, since Chromium blocks a top-level navigation to a data: URL.
    const auto file = [&](const char* name, const std::string& html) {
      std::ofstream(out / name) << html;
      return "file://" + (out / name).string();
    };
    const auto next_document = file(
        "next.html",
        page_html("next document", "", "<p id=next>The page navigated by itself while hidden.</p>"));
    auto wander = open(hiding, file("wanders.html",
                                    page_html("wanders", "window.onHidden=()=>setTimeout(()=>{"
                                                         "location.href=" +
                                                             Json(next_document).dump() + "},0);")));
    auto reload = open(hiding, page_url("reload"));
    auto closing = open(hiding, page_url("closing"));
    auto dialog = open(hiding, page_url("dialog",
                                        "window.onHidden=()=>setTimeout(()=>{"
                                        "alert('from a hidden page');document.title='answered'},0);"));
    auto agent_page = hiding.main_page();
    agent_page.set_timeout(15s);
    agent_page.navigate(kAgentPage);
    suitecut::AgentDriver driver(hiding);
    suitecut::SimpleAgent agent(driver);
    auto before_restart = open(*relaunched, page_url("before restart"));
    auto control = open(drawing, page_url("control"));
    auto never_hidden = open(drawing, page_url("never hidden"));

    watched.subscribe_frames(true);
    dialog.command("dialog", Json{{"action", "subscribe"}, {"enabled", true}});
    form.locator("#text").fill("kept while hidden");
    form.evaluate("scrollTo(0,1500),1");
    const double idle_start = read_log(idle).page.at("now").as_double();

    pump.run(kHidden);

    // Phase B, the idle page: a screenshot is its first command since it hid.
    {
      const auto png = idle.screenshot(Json{{"format", "png"}});
      std::ofstream(out / "hidden-capture.png", std::ios::binary)
          .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
      const auto image = suitecut::decode_png(png);
      check(image.width == 640 && image.height == 480,
            "a screenshot of a hidden page has the viewport's size");
      const auto at = (static_cast<std::size_t>(image.height / 2) * image.width + image.width / 2) * 4;
      const Rgb pixel{image.rgba.at(at), image.rgba.at(at + 1), image.rgba.at(at + 2)};
      report.metric("hiddenCapturePixel", Json::array{pixel.r, pixel.g, pixel.b});
      check(is_blue(pixel), "it shows what the page drew while hidden, painted after waking it");
      const auto log = read_log(idle);
      check(states(log, {"hidden", "visible"}),
            "a page nothing needs hid, and the screenshot showed it again", log.events);
      const double hid_after = log.at(0, "at") - idle_start;
      report.metric("idleHidAfterMs", hid_after);
      check(hid_after >= 29000 && hid_after <= 36000,
            "it hid once the 30 s grace after its last command ended", hid_after);
      check(log.at(1, "rafs") - log.at(0, "rafs") <= 1,
            "no animation frame ran while it was hidden", log.events);
      const double hidden_s = (log.at(1, "at") - log.at(0, "at")) / 1000;
      const double ticks = log.at(1, "ticks") - log.at(0, "ticks");
      report.metric("hiddenIntervalTicksPerSecond", ticks / hidden_s);
      check(ticks <= hidden_s + 2,
            "its 100 ms timer was throttled to about once a second while hidden",
            Json{{"ticks", ticks}, {"seconds", hidden_s}});
    }

    // The page with a frame subscriber, and the engine without the option.
    {
      const auto log = read_log(watched);
      check(log.count() == 0, "a page with a frame subscriber did not hide", log.events);
      check(log.number("rafs") >= 600, "and its animation frames kept running");
      check(!pump.of(watched.id()).frames.empty(), "and its subscriber received frames");
      const auto plain = read_log(control);
      check(plain.count() == 0, "without hide_background_pages a page nothing needs does not hide",
            plain.events);
      check(plain.number("rafs") >= 600, "and its animation frames keep running");
    }

    // A PDF of a hidden page.
    {
      const auto bytes = pdf.pdf();
      check(bytes.size() > 500 && std::string(bytes.begin(), bytes.begin() + 5) == "%PDF-",
            "a PDF of a hidden page is a PDF");
      check(states(read_log(pdf), {"hidden", "visible"}), "the PDF woke the page it printed");
    }

    // Scroll position, form text and timers come back as they were.
    {
      const auto log = read_log(form, ",scrollY:scrollY,text:document.querySelector('#text').value");
      check(states(log, {"hidden", "visible"}), "the form page hid and woke");
      check(log.page.at("scrollY").as_int() == 1500, "its scroll position is where it was",
            log.page);
      check(log.page.at("text") == Json("kept while hidden"), "its form text is still there",
            log.page);
      const double ticks = log.number("ticks");
      std::this_thread::sleep_for(1s);
      const double resumed = read_log(form).number("ticks") - ticks;
      report.metric("resumedIntervalTicksPerSecond", resumed);
      check(resumed >= 7, "its 100 ms timer runs at full rate again once shown", resumed);
    }

    // A hidden page that navigated by itself loaded its next document hidden.
    {
      const auto log = read_log(wander, ",next:!!document.querySelector('#next')");
      report.metric("navigatedWhileHidden", log.page);
      check(log.page.at("next") == Json(true), "a hidden page navigated by itself");
      check(log.page.at("initialState") == Json("hidden"),
            "its new document loaded hidden, not drawn for nobody", log.page);
      check(states(log, {"visible"}), "and the next command showed it", log.events);
      check(log.at(0, "rafs") <= 1, "it ran no animation frame before that", log.events);
    }

    // A reload of a hidden page loads visible: it is a command.
    {
      reload.reload();
      const auto log = read_log(reload);
      check(log.page.at("initialState") == Json("visible") && log.count() == 0,
            "a reload of a hidden page loads its document visible", log.page);
    }

    // Closing a hidden page.
    {
      const int id = closing.id();
      const auto start = Clock::now();
      closing.close();
      const double took = ms_since(start);
      report.metric("closeHiddenPageMs", took);
      check(took < 3000, "closing a hidden page is prompt", took);
      check(!has_page(hiding.pages(), id), "and it is gone from the engine's pages");
    }

    // A dialog the hidden page opened reached the client; answering it lets
    // the page go on.
    {
      const auto& dialogs = pump.of(dialog.id()).dialogs;
      std::string id;
      for (const auto& event : dialogs)
        if (event.contains("state") && event.at("state") == Json("opened") &&
            event.at("message") == Json("from a hidden page"))
          id = event.at("id").as_string();
      check(!id.empty(), "an alert a hidden page opened reached the client");
      dialog.command("dialog", Json{{"action", "answer"},
                                    {"dialogId", id},
                                    {"accept", true},
                                    {"promptText", ""}});
      (void)dialog.wait_for_function("document.title==='answered'");
      const auto log = read_log(dialog);
      check(log.page.at("title") == Json("answered"), "answering it lets the page go on");
      check(log.count() >= 2 && log.state(0) == "hidden" &&
                log.state(log.count() - 1) == "visible",
            "the page was hidden when it opened the alert and shown to answer it", log.events);
    }

    // The agent's tools on an unwatched tab.
    {
      const auto observed = agent.call("observe", Json{{"format", "outline"}});
      const auto outline = observed.contains("outline") ? observed.at("outline").as_string() : "";
      std::smatch match;
      check(std::regex_search(outline, match, std::regex(R"(button "Paint" \[ref=(e\d+)\])")),
            "the agent observes a hidden tab", observed);
      const auto acted = agent.call("act", Json{{"action", "click"}, {"ref", match[1].str()}});
      check(acted.contains("ok") && acted.at("ok") == Json(true), "and acts on it", acted);
      const auto log = read_log(agent_page);
      check(log.number("clicks") == 1, "the click reached the page", log.page);
      check(log.count() >= 2 && log.state(0) == "hidden" &&
                log.state(log.count() - 1) == "visible",
            "the tab was hidden until the agent's first call", log.events);
    }

    // Closing an engine whose pages are hidden, and relaunching it.
    {
      // Its page has had no command since it opened, so it is hidden.
      (void)before_restart;
      const auto start = Clock::now();
      relaunched->close();
      const double took = ms_since(start);
      report.metric("closeEngineMs", took);
      check(took < 5000, "an engine with hidden pages closes promptly", took);
      relaunched.emplace(launch(engine, true));
    }
    auto after_restart = open(*relaunched, page_url("after restart"));

    // A tab switch: the watched page's subscriber moves to a hidden page.
    // The same switch on a page that was never hidden is the baseline.
    const auto baseline = switch_to(never_hidden, drawn);
    never_hidden.subscribe_frames(false);
    watched.subscribe_frames(false);
    const double watched_left = read_log(watched).page.at("now").as_double();
    const auto woke = switch_to(switched, pump);
    report.metric("attachToFirstFrameMs",
                  Json{{"hiddenPage", woke.first_ms}, {"neverHiddenPage", baseline.first_ms}});
    report.metric("inputToPaintMs",
                  Json{{"afterShowing", woke.paint_ms}, {"neverHiddenPage", baseline.paint_ms}});
    check(baseline.first_ms >= 0 && baseline.paint_ms >= 0,
          "a page that was never hidden delivers a frame and paints a click");
    check(woke.first_ms >= 0 && woke.first_ms < 1000,
          "a page switched to while hidden delivers a frame within a second", woke.first_ms);
    check(woke.first && is_blue(*woke.first),
          "its first frame is what it drew while hidden, not the picture from before it hid",
          woke.first ? Json::array{woke.first->r, woke.first->g, woke.first->b} : Json{});
    check(woke.paint_ms >= 0 && woke.paint_ms < 1000, "it paints a click within a second",
          woke.paint_ms);

    // A new tab opened with a viewer.
    auto opened_watched = open(hiding, page_url("opened with a viewer"));
    opened_watched.subscribe_frames(true);

    // Phase C: the graces of everything above end.
    pump.run(kHidden);

    {
      const auto log = read_log(watched);
      check(log.count() >= 2 && log.state(log.count() - 2) == "hidden" &&
                log.state(log.count() - 1) == "visible",
            "the page switched away from hid once its grace ended", log.events);
      check(log.at(log.count() - 2, "at") - watched_left >= 29000,
            "not before the grace after its subscriber left");
      const auto shown = read_log(switched);
      check(states(shown, {"hidden", "visible"}),
            "the page switched to was hidden until the switch and stayed drawn after it",
            shown.events);
      switched.subscribe_frames(false);
      const auto fresh = read_log(opened_watched);
      check(fresh.count() == 0, "a new tab opened with a viewer never hid", fresh.events);
      check(!pump.of(opened_watched.id()).frames.empty(), "and its viewer received frames");
      opened_watched.subscribe_frames(false);
      const auto restarted = read_log(after_restart);
      check(states(restarted, {"hidden", "visible"}),
            "a relaunched engine hides a page nothing needs", restarted.events);
    }

    // A viewer arriving at a hidden page gets a frame at once though the
    // page has not changed since it hid.
    {
      const auto attached = Clock::now();
      idle.subscribe_frames(true);
      const double first = pump.first_frame(idle.id(), attached, 2000ms,
                                            [](const Frame&) { return true; });
      idle.subscribe_frames(false);
      check(first >= 0, "subscribing to a static hidden page delivers a frame at once", first);
      const auto log = read_log(idle);
      check(log.count() == 4 && log.state(2) == "hidden" && log.state(3) == "visible",
            "that page had hidden again and the subscription showed it", log.events);
    }

    hiding.close();
    drawing.close();
    relaunched->close();
    report.json["ok"] = true;
  } catch (const std::exception& error) {
    report.json["error"] = error.what();
  }
  std::ofstream(out / "results.json") << report.json.dump() << '\n';
  std::cout << report.json.dump() << '\n';
  return report.json.at("ok") == Json(true) ? 0 : 1;
}
