// SPDX-License-Identifier: MIT
// What a page's popups and its screen are, against a real engine: a popup has
// the size its page gave it, bounded by the page's screen, and its page-created
// event says how it was asked for; a host's display is the page's window.screen,
// and gives events their place on it, its free part bounds popups; and without
// a host's display a page's screen is its view, as it was.
//
// This is the case cpp.popup-and-screen of tests/cef.
//
// usage: suitecut-native-popup_and_screen BROWSER OUT_DIR
// Writes OUT_DIR/results.json.
#include "http_fixture.hpp"
#include "suitecut/browser.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

using suitecut::Json;
namespace fs = std::filesystem;

namespace {
const char* const opener = R"HTML(<!doctype html><meta charset="utf-8"><title>Opener</title>
<style>body{margin:0}button,a{display:block;height:30px;width:200px}
select{position:absolute;left:20px;bottom:10px;width:160px}</style>
<button onclick="window.open('/child','sized','popup,width=420,height=300,left=30,top=60')">Sized</button>
<button onclick="window.open('/child','wide','popup,width=420')">Wide</button>
<button onclick="window.open('/child','huge','popup,width=90000,height=80000')">Huge</button>
<button onclick="window.open('/child','tiny','popup,width=1,height=1')">Tiny</button>
<button onclick="window.open('/child','plain')">Plain</button>
<a href="/child" target="_blank">Link</a>
<div style="height:2000px"></div><select><option>One<option>Two<option>Three<option>Four</select>
<script>addEventListener('mousedown',e=>{window.at=[e.screenX-e.clientX,e.screenY-e.clientY]})</script>)HTML";
const char* const facts =
    "[screen.width,screen.height,screen.availWidth,screen.availHeight,screen.availLeft,"
    "screen.availTop,screenX,screenY,innerWidth,innerHeight]";
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: suitecut-native-popup_and_screen BROWSER OUT_DIR\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  Json::array checks;
  bool all = true;
  const auto check = [&](const std::string& name, bool ok, const Json& detail = {}) {
    all = all && ok;
    Json row{{"name", name}, {"ok", ok}};
    if (!ok) {
      if (!detail.is_null()) row["detail"] = detail;
      std::cerr << "FAIL " << name << ' ' << detail.dump().substr(0, 900) << '\n';
    }
    checks.emplace_back(std::move(row));
  };
  std::string failure;
  try {
    fs::create_directories(out);
    HttpFixture site([&](const std::string&, const std::string& path) {
      HttpFixture::Reply reply;
      reply.body = path.starts_with("/child") ? "<!doctype html><title>Child</title>child" : opener;
      return reply;
    });
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    auto browser = suitecut::Browser::launch(options);
    {
      const auto list = [](std::initializer_list<int> numbers) {
        Json::array values;
        for (const int number : numbers) values.emplace_back(number);
        return Json(std::move(values));
      };
      const auto viewport = [&](suitecut::Page& page, int width, int height) {
        page.command("viewport", Json{{"width", width}, {"height", height}});
      };
      // Clicks a control and gives the page it opened, with what its page-created event says.
      const auto opened = [&](suitecut::Page& page, const std::string& text, Json& asked) {
        while (browser.transport()->poll()) {
        }
        page.get_by_text(text).click();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
          const auto packet = browser.transport()->poll(std::chrono::milliseconds(200));
          if (!packet || packet->payload.empty() ||
              Json::parse(packet->header).at("type") != Json("context"))
            continue;
          const auto event =
              Json::parse(std::string(packet->payload.begin(), packet->payload.end()));
          if (event.at("event") != Json("page-created")) continue;
          asked = event.contains("popup") ? event.at("popup") : Json{};
          auto popup = browser.page(static_cast<int>(event.at("pageId").as_int()));
          // The popup's first document replaces its blank one while this looks.
          for (std::string title; title != "Child";) try {
              title =
                  popup.evaluate("document.readyState==='complete'?document.title:''").as_string();
            } catch (const std::exception&) {
              if (std::chrono::steady_clock::now() > deadline) throw;
            }
          return popup;
        }
        throw std::runtime_error("No popup from " + text);
      };

      auto page = browser.new_page();
      viewport(page, 1000, 700);
      page.navigate(site.origin() + "/");
      check("without a host's display a page's screen is its view",
            page.evaluate(facts) == list({1000, 700, 1000, 700, 0, 0, 0, 0, 1000, 700}),
            page.evaluate(facts));

      Json asked;
      {
        auto popup = opened(page, "Sized", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("a popup has the size its page gave it", size == list({420, 300}), size);
        check("its event says how it was asked for",
              asked == Json{{"disposition", "popup"},
                            {"userGesture", true},
                            {"x", 30},
                            {"y", 60},
                            {"width", 420},
                            {"height", 300}},
              asked);
      }
      {
        auto popup = opened(page, "Wide", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("a side the page left out is the opener's", size == list({420, 700}), size);
      }
      {
        auto popup = opened(page, "Huge", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("a popup is no larger than the page's screen", size == list({1000, 700}), size);
      }
      {
        auto popup = opened(page, "Tiny", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("nor smaller than browsers allow", size == list({100, 100}), size);
      }
      {
        auto popup = opened(page, "Plain", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("one without a size has its opener's", size == list({1000, 700}), size);
        check("and is a tab", asked == Json{{"disposition", "tab"}, {"userGesture", true}}, asked);
      }
      {
        auto popup = opened(page, "Link", asked);
        check("a link to a new tab is one too", asked.at("disposition") == Json("tab"), asked);
      }

      const auto rect = [](int x, int y, int width, int height) {
        return Json{{"x", x}, {"y", y}, {"width", width}, {"height", height}};
      };
      page.command("screen", Json{{"screen", rect(-1920, 0, 1920, 1200)},
                                  {"available", rect(-1920, 25, 1920, 1100)},
                                  {"position", Json{{"x", -1500}, {"y", 130}}}});
      const auto seen = page.evaluate(facts);
      check("a host's display is the page's screen, with the view's place on it",
            seen == list({1920, 1200, 1920, 1200, -1920, 0, -1500, 130, 1000, 700}), seen);
      viewport(page, 900, 600);
      const auto resized = page.evaluate(facts);
      check("a resize keeps it",
            resized == list({1920, 1200, 1920, 1200, -1920, 0, -1500, 130, 900, 600}), resized);
      int late = 0;
      for (int turn = 0; turn < 60; ++turn) {
        const int width = 700 + turn * 5;
        viewport(page, width, 500);
        if (page.evaluate("[innerWidth,innerHeight]") != list({width, 500})) ++late;
      }
      check("a page has its new size when a resize is answered", late == 0, late);
      viewport(page, 900, 600);
      page.screenshot(Json{{"fullPage", true}});
      check("and after a full-page screenshot the same screen", page.evaluate(facts) == resized,
            page.evaluate(facts));
      page.get_by_text("Plain").click(Json{{"button", "right"}});
      const auto at = page.evaluate("at");
      check("an event's screen position is on it", at == list({-1500, 130}), at);
      {
        auto popup = opened(page, "Huge", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight,screen.width]");
        check("it bounds a popup and is the popup's own", size == list({1920, 1100, 1920}), size);
      }
      // The list of a <select> at the view's bottom is inside the view, whatever the screen.
      page.evaluate("scrollTo(0,0)");
      page.evaluate("document.querySelector('select').style.position='fixed'");
      page.locator("select").click();
      Json open;
      for (int tries = 0; tries < 200 && !open.is_object(); ++tries) {
        const auto state = page.command("diagnostics");
        if (state.contains("openList"))
          open = state.at("openList");
        else
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      check("a select's list opens inside its view",
            open.is_object() && open.at("y").as_int() >= 0 && open.at("height").as_int() > 0 &&
                open.at("y").as_int() + open.at("height").as_int() <= 600,
            open);
      if (open.is_object()) {
        const auto point = [&](const char* type) {
          return Json{{"kind", "mouse"},
                      {"action", type},
                      {"backend", "cef"},
                      {"button", "left"},
                      {"x", open.at("x").as_int() + 30},
                      {"y", open.at("y").as_int() + open.at("height").as_int() * 5 / 8}};
        };
        for (const char* type : {"move", "down", "up"}) page.command("input", point(type));
        page.wait_for_function("document.querySelector('select').value==='Three'");
      }
      check("and takes a click where it is drawn",
            page.evaluate("document.querySelector('select').value") == Json("Three"));
      std::string refused;
      try {
        page.command("screen", Json{{"screen", rect(0, 0, 0, 5)}});
      } catch (const std::exception& error) {
        refused = error.what();
      }
      check("a screen without sides is refused",
            refused.find("Invalid native screen") != std::string::npos, refused);
      page.command("screen", Json::object{});
      const auto back = page.evaluate(facts);
      check("taken back, the view is the screen again",
            back == list({900, 600, 900, 600, 0, 0, 0, 0, 900, 600}), back);

      // A context's own viewport and screen come first.
      auto context = browser.new_context(Json{{"viewport", Json{{"width", 640}, {"height", 480}}},
                                              {"screen", Json{{"width", 800}, {"height", 600}}}});
      auto emulated = context.new_page();
      emulated.navigate(site.origin() + "/");
      emulated.command("screen", Json{{"screen", rect(0, 0, 1920, 1200)}});
      const auto own = emulated.evaluate("[screen.width,screen.height,innerWidth,innerHeight]");
      check("a context's emulated screen stays", own == list({800, 600, 640, 480}), own);
      {
        auto popup = opened(emulated, "Sized", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("its popup has the size the page gave, over the context's viewport",
              size == list({420, 300}), size);
      }
      {
        auto popup = opened(emulated, "Plain", asked);
        const auto size = popup.evaluate("[innerWidth,innerHeight]");
        check("and else the context's viewport", size == list({640, 480}), size);
      }
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " popup and screen checks"
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
