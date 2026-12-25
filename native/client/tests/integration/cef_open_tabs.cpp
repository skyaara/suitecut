// SPDX-License-Identifier: MIT
// Things an ordinary page does that once closed its tab, against a real
// engine: two iframes of one other site in a context with a locale, a drop that
// removes an iframe, replaces the document or outlasts its command, and an
// iframe whose process is busy for longer than the engine's 30 seconds.
//
// This is the case cpp.open-tabs of tests/cef.
//
// usage: suitecut-native-cef_open_tabs BROWSER OUT_DIR
// Writes OUT_DIR/results.json. Takes about 45 seconds, for the busy iframe.
#include "http_fixture.hpp"
#include "suitecut/browser.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

using suitecut::Json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: suitecut-native-cef_open_tabs BROWSER OUT_DIR\n";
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
  // What a step says when it fails; empty when it works.
  const auto attempt = [](auto&& step) {
    try {
      step();
    } catch (const std::exception& error) {
      return std::string(error.what()) + " ";
    }
    return std::string{};
  };
  // Asks until the answer is the expected one, and gives the last answer.
  const auto eventually = [&](auto&& ask, const Json& expected) {
    Json last;
    for (const auto end = std::chrono::steady_clock::now() + 10s;
         last != expected && std::chrono::steady_clock::now() < end;
         std::this_thread::sleep_for(50ms)) {
      const auto error = attempt([&] { last = ask(); });
      if (!error.empty()) last = error;
    }
    return last;
  };
  std::string failure;
  try {
    fs::create_directories(out);
    // The same server by its other name is another site, with its own process.
    std::string other;
    HttpFixture site([&](const std::string&, const std::string& path) {
      HttpFixture::Reply reply;
      if (path == "/two") {
        reply.body = "<iframe id=a src='" + other + "/child?a'></iframe><iframe id=b src='" +
                     other + "/child?b'></iframe>";
      } else if (path.starts_with("/child")) {
        reply.body = "<p>child</p>";
      } else if (path == "/busy") {
        reply.body =
            "<script>setTimeout(()=>{const t=Date.now();while(Date.now()-t<37000);},500)</script>";
      } else if (path.starts_with("/drag")) {
        const std::string drop =
            path == "/drag-frame" ? "x.remove();document.title='dropped'"
            : path == "/drag-away"
                ? "location='/next'"
                : "const t=Date.now();while(Date.now()-t<3000);document.title='dropped'";
        reply.body =
            "<div id=s draggable=true style='width:80px;height:80px;background:red'></div>"
            "<div id=t style='width:200px;height:200px;background:#ccc'></div>"
            "<iframe id=x srcdoc='<p>x'></iframe><button id=k onclick='window.k=1'>k</button>"
            "<script>s.ondragstart=e=>e.dataTransfer.setData('text/plain','x');"
            "t.ondragover=e=>e.preventDefault();t.ondrop=e=>{e.preventDefault();" +
            drop + "}</script>";
      } else {
        reply.body = "<title>next</title><p>next</p><button id=k onclick='window.k=1'>k</button>";
      }
      return reply;
    });
    other = "http://localhost" + site.origin().substr(site.origin().rfind(':'));
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    auto browser = suitecut::Browser::launch(options);

    // The busy iframe goes first, so the other checks run while it is busy.
    auto host = browser.new_page();
    host.navigate(site.origin() + "/next");
    const auto add = [&](const std::string& id, const std::string& path) {
      host.evaluate("{const f=document.createElement('iframe');f.id='" + id + "';f.src='" + other +
                    path + "';document.body.append(f)}1");
    };
    add("busy", "/busy");
    std::this_thread::sleep_for(1500ms);
    add("late", "/child?late");
    const auto added = std::chrono::steady_clock::now();

    {
      auto context = browser.new_context(Json{{"locale", "de-DE"}, {"timezoneId", "Asia/Tokyo"}});
      auto page = context.new_page();
      const auto error = attempt([&] { page.navigate(site.origin() + "/two"); });
      check("a page with two iframes of one other site loads in a context with a locale",
            error.empty(), error);
      const auto facts = [&](const std::string& id) {
        return eventually(
            [&] {
              return page.frame_locator("#" + id).evaluate(
                  "[location.search,Intl.DateTimeFormat().resolvedOptions().locale,"
                  "Intl.DateTimeFormat().resolvedOptions().timeZone]");
            },
            Json(Json::array{"?" + id, "de-DE", "Asia/Tokyo"}));
      };
      for (const std::string id : {"a", "b"}) {
        const auto seen = facts(id);
        check("iframe " + id + " has its context's locale and time zone",
              seen == Json(Json::array{"?" + id, "de-DE", "Asia/Tokyo"}), seen);
      }
      page.evaluate("document.getElementById('a').remove();1");
      std::this_thread::sleep_for(1s);
      const auto left = facts("b");
      check("iframe b keeps them when iframe a goes",
            left == Json(Json::array{"?b", "de-DE", "Asia/Tokyo"}), left);
    }

    const auto drag = [&](const std::string& path, std::chrono::milliseconds limit,
                          const std::string& title, bool works, const std::string& what) {
      auto page = browser.new_page();
      page.navigate(site.origin() + path);
      const auto error = attempt([&] {
        page.locator("#s").with_timeout(limit).drag_to(page.locator("#t").with_timeout(limit));
      });
      check(what + (works ? " succeeds" : " fails its command"), error.empty() == works, error);
      const auto seen = eventually([&] { return Json(page.title()); }, Json(title));
      check(what + " took place", seen == Json(title), seen);
      const auto clicked = eventually(
          [&] {
            page.locator("#k").click(5s);
            return page.evaluate("window.k||0");
          },
          Json(1));
      check(what + " leaves the page to be clicked", clicked == Json(1), clicked);
    };
    drag("/drag-frame", 10s, "dropped", true, "a drop that removes an iframe");
    drag("/drag-away", 10s, "next", true, "a drop that replaces the document");
    drag("/drag-slow", 1500ms, "dropped", false, "a drop that outlasts its command");

    std::this_thread::sleep_until(added + 32s);
    const auto alive = eventually([&] { return host.evaluate("1+1"); }, Json(2));
    check("a page lives while its iframe's process is busy", alive == Json(2), alive);
    std::this_thread::sleep_until(added + 37s);
    const auto late =
        eventually([&] { return host.frame_locator("#late").evaluate("document.body.innerText"); },
                   Json("child"));
    check("and the iframe that waited for it loads", late == Json("child"), late);
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " open tab checks"
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
