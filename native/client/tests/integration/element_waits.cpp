// SPDX-License-Identifier: MIT
// The waits and state reads of the C++ API and the agent's `wait_for`, which are
// the same calls for every engine: an element that appears, goes, shows or
// hides; text; an address reached by a link, by a script and by a fragment; an
// element's states; and what each says when it does not come.
//
// This is the case cpp.element-waits of tests/cef.
//
// usage: suitecut-native-element_waits BROWSER OUT_DIR [--backend cef|chromium]
// Writes OUT_DIR/results.json.
#include "http_fixture.hpp"
#include "suitecut/agent_driver.hpp"
#include "suitecut/browser.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>

using suitecut::Json;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {
const char* const body = R"HTML(<!doctype html><meta charset="utf-8"><title>Waits</title>
<p id=here>Already here</p><p id=unseen hidden>Not shown</p><p class=two>One</p><p class=two>Two</p>
<input id=on type=checkbox checked><label id=labelled><input type=checkbox>Off</label>
<input id=off disabled><input id=locked readonly value=x><div id=drawn role=checkbox aria-checked=true>x</div>
<div id=root></div><a id=next href="/next">Next</a>
<script>
const later=(ms,f)=>setTimeout(f,ms);
window.start=()=>{
  later(300,()=>{const p=document.createElement('p');p.id='late';p.textContent='Came later';root.append(p);});
  later(300,()=>{unseen.hidden=false;});
  later(700,()=>{here.hidden=true;});
  later(700,()=>{document.querySelector('.two').remove();});
};
</script><iframe src="/frame"></iframe>)HTML";
}  // namespace

int main(int argc, char** argv) {
  const std::string backend = argc == 5 ? argv[4] : "cef";
  if ((argc != 3 && argc != 5) || (argc == 5 && std::string(argv[3]) != "--backend")) {
    std::cerr << "usage: suitecut-native-element_waits BROWSER OUT_DIR [--backend cef|chromium]\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  Json::array checks;
  bool all = true;
  const auto check = [&](const std::string& name, bool ok, const std::string& detail = "") {
    all = all && ok;
    checks.emplace_back(Json{{"name", name}, {"ok", ok}});
    if (!ok) std::cerr << "FAIL " << name << ' ' << detail.substr(0, 600) << '\n';
  };
  // Runs one call: "" when it returned, else what it threw.
  const auto said = [](const std::function<void()>& call) -> std::string {
    try {
      call();
      return "";
    } catch (const std::exception& error) {
      return error.what();
    }
  };
  std::string failure;
  try {
    fs::create_directories(out);
    HttpFixture site([&](const std::string&, const std::string& path) {
      HttpFixture::Reply reply;
      reply.body = path == "/frame"  ? "<p id=inner>In the frame</p>"
                   : path == "/next" ? "<title>Next</title><p>Next page</p>"
                                     : body;
      return reply;
    });
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    auto browser = backend == "cef" ? suitecut::Browser::launch(options)
                                    : suitecut::Browser::launch_chromium(options);
    {
      auto page = browser.new_page();
      page.navigate(site.origin() + "/");
      const auto works = [&](const std::string& name, const std::function<void()>& call) {
        const auto error = said(call);
        check(name, error.empty(), error);
      };
      const auto stated = [&](const char* css, const char* name, bool expected,
                              bool (suitecut::Locator::*read)() const) {
        bool value = !expected;
        const auto error = said([&] { value = (page.locator(css).*read)(); });
        check(std::string(css) + (expected ? " is " : " is not ") + name,
              error.empty() && value == expected, error);
      };
      using L = suitecut::Locator;
      stated("#here", "visible", true, &L::is_visible);
      stated("#here", "hidden", false, &L::is_hidden);
      stated("#unseen", "visible", false, &L::is_visible);
      stated("#none", "visible", false, &L::is_visible);
      stated("#none", "hidden", true, &L::is_hidden);
      stated("#off", "enabled", false, &L::is_enabled);
      stated("#off", "disabled", true, &L::is_disabled);
      stated("#on", "enabled", true, &L::is_enabled);
      stated("#on", "checked", true, &L::is_checked);
      stated("#labelled", "checked", false, &L::is_checked);
      stated("#drawn", "checked", true, &L::is_checked);
      stated("#locked", "editable", false, &L::is_editable);

      page.evaluate("start()");
      const auto began = Clock::now();
      works("an element that comes later", [&] { page.wait_for_selector("#late"); });
      works("text that comes later", [&] { page.wait_for_text("Came later"); });
      works("an element shown later", [&] { page.wait_for_selector("#unseen", "visible"); });
      works("an element hidden later", [&] { page.wait_for_selector("#here", "hidden"); });
      check("each is waited for", Clock::now() - began > std::chrono::milliseconds(500));
      works("one that is there, hidden or not",
            [&] { page.wait_for_selector("#here", "attached"); });
      works("one that is not there", [&] { page.wait_for_selector("#none", "detached"); });
      works("an element in a frame",
            [&] { page.frame_locator("iframe").locator("#inner").wait_for("visible"); });

      const auto brief = page.with_timeout(suitecut::Timeout{400});
      check("one that does not come times out",
            said([&] { brief.wait_for_selector("#none"); }).find("timed out") != std::string::npos);
      check("a broken selector is an error, not a wait that held",
            !said([&] { brief.wait_for_selector("p[[", "detached"); }).empty());

      const auto to = [&](const std::string& script, const std::string& url) {
        return said([&] {
          page.evaluate(script);
          page.wait_for_url(site.origin() + url);
        });
      };
      auto error = to("void setTimeout(()=>history.pushState({},'','/pushed'),300)", "/pushed");
      check("an address a script set", error.empty(), error);
      error = to("void setTimeout(()=>location.hash='part',300)", "/pushed#part");
      check("an address with a fragment", error.empty(), error);
      error = to("void setTimeout(()=>document.getElementById('next').click(),300)", "/next");
      check("an address a link led to, loaded",
            error.empty() && page.evaluate("document.readyState") == Json("complete") &&
                page.title() == "Next",
            error);
      error = said([&] { page.wait_for_url(site.origin() + "/next"); });
      check("the address the page already has", error.empty(), error);
      const auto after = page.with_timeout(suitecut::Timeout{400});
      check("an address that does not come times out",
            said([&] { after.wait_for_url(site.origin() + "/never"); }).find("timed out") !=
                std::string::npos);
    }
    {
      suitecut::AgentDriver agent(browser);
      const auto wait = [&](Json args) {
        return said([&] { agent.call("wait_for", std::move(args)); });
      };
      agent.call("navigate", Json{{"url", site.origin() + "/"}});
      agent.call("evaluate", Json{{"expression", "start()"}});
      auto error = wait(Json{{"text", "Came later"}});
      check("the agent's wait_for takes text", error.empty(), error);
      error = wait(Json{{"selector", "#here"}, {"state", "hidden"}});
      check("a selector and a state", error.empty(), error);
      error = wait(Json{{"url", site.origin() + "/"}});
      check("and a URL", error.empty(), error);
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " element wait checks"
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
