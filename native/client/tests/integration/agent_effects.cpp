// SPDX-License-Identifier: MIT
// What the agent's act says an action did, against a real browser and a server
// whose answers take their time: the observation is taken after the answers to
// the requests the action started, also when one leads to the next; the
// requests that changed something or failed are listed, and those still
// without an answer; a page's own polling neither holds an action up nor is
// taken for its doing; and a filled field that did not keep its value says so.
//
// This is the case cpp.agent-effects of tests/cef, run there against the engine.
//
// usage: suitecut-native-agent_effects BROWSER OUT_DIR
// Writes OUT_DIR/results.json.
#include "http_fixture.hpp"
#include "suitecut/agent_driver.hpp"
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
using suitecut::Json;
namespace fs = std::filesystem;
namespace {
const char* const app = R"HTML(<!doctype html><meta charset="utf-8"><title>App</title>
<button id="save">Save</button><button id="chain">Chain</button><button id="bad">Break</button>
<button id="hang">Hang</button><button id="look">Look</button><button id="beacon">Beacon</button>
<label>Phone <input id="phone"></label><label>Code <input id="pin" type="password" maxlength="4"></label>
<label>Note <input id="note"></label><label>Short <input id="short" maxlength="5"></label>
<form action="/login?token=abc" method="post"><label>User <input name="user"></label><button>Sign in</button></form>
<a href="/other" target="_blank">New tab</a><a href="/other" id="own">Handled</a>
<a href="/other" id="route">Route</a><a href="/file">Download</a><a href="/nothing">Nothing</a>
<a href="/late">Late</a>
<p id="out">idle</p>
<script>
const say=t=>{out.textContent=t};
save.onclick=async()=>{const r=await fetch('/api/save?key=secret',{method:'POST',body:'x'});say('saved '+r.status)};
chain.onclick=async()=>{await fetch('/api/first');const r=await fetch('/api/second',{method:'PUT'});say('chained '+r.status)};
bad.onclick=async()=>{const r=await fetch('/api/broken');say('broken '+r.status)};
hang.onclick=()=>{fetch('/api/never').catch(()=>{});say('hanging')};
look.onclick=()=>say('looked');
beacon.onclick=()=>{navigator.sendBeacon('/api/beacon','x');say('beaconed')};
phone.oninput=()=>{const d=phone.value.replace(/\D/g,'');phone.value=d.length>3?'('+d.slice(0,3)+') '+d.slice(3):d};
own.onclick=e=>{e.preventDefault();say('handled')};
route.onclick=async e=>{e.preventDefault();const r=await fetch('/api/first');history.pushState(0,'','/routed');say('routed')};
const poll=()=>fetch('/poll?'+Math.random()).then(poll,()=>{});poll();
</script>)HTML";
// A list with its own scrolling in a page that scrolls too, a field for a long text, and a
// button that is there only after a request.
const char* const lists = R"HTML(<!doctype html><meta charset="utf-8"><title>Lists</title>
<style>body{margin:0;height:4000px}#list{position:absolute;left:20px;top:20px;width:200px;height:200px;overflow:auto}
#list div{height:40px}textarea{position:absolute;left:300px;top:20px}#more{position:absolute;left:300px;top:200px}</style>
<div id="list"></div><textarea aria-label="Essay"></textarea><button id="more">More</button>
<script>
for(let i=0;i<100;i++)list.append(Object.assign(document.createElement('div'),{textContent:'Row '+i}));
more.onclick=async()=>{await fetch('/api/first');const b=document.createElement('button');
b.textContent='Second';b.style='position:absolute;left:300px;top:260px';document.body.append(b)};
</script>)HTML";
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: suitecut-native-agent_effects BROWSER OUT_DIR\n";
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
      std::cerr << "FAIL " << name << ' ' << detail.dump().substr(0, 1200) << '\n';
    }
    checks.emplace_back(std::move(row));
  };
  std::string failure;
  try {
    fs::create_directories(out);
    std::atomic<bool> closing{false};
    const auto pause = [&](int ms) {
      for (int spent = 0; spent < ms && !closing; spent += 10)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
    HttpFixture site([&](const std::string& method, const std::string& path) {
      HttpFixture::Reply reply;
      const auto is = [&](const char* start) { return path.starts_with(start); };
      if (is("/api/save")) pause(400), reply.status = 201;
      if (is("/api/first")) pause(300);
      if (is("/api/second")) pause(300), reply.status = 202;
      if (is("/api/broken")) pause(200), reply.status = 500;
      if (is("/api/never")) pause(20000);
      if (is("/poll")) pause(150);
      if (is("/login") && method == "POST") {
        reply.status = 303;
        reply.headers = "Location: /home\r\n";
      }
      if (is("/home"))
        reply.body =
            "<!doctype html><title>Home</title><p id=out>wait</p><script>"
            "fetch('/api/first').then(()=>{out.textContent='Welcome'})</script>";
      if (is("/lists")) reply.body = lists;
      if (is("/other")) reply.body = "<!doctype html><title>Other</title>other";
      if (is("/late")) pause(2600), reply.body = "<!doctype html><title>Late</title>arrived";
      if (is("/nothing")) reply.status = 204;
      if (is("/file")) {
        reply.type = "application/octet-stream";
        reply.headers = "Content-Disposition: attachment; filename=\"file.bin\"\r\n";
        reply.body = "data";
      }
      if (path == "/") reply.body = app;
      return reply;
    });
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    auto browser = suitecut::Browser::launch(options);
    {
      suitecut::AgentDriver driver(browser);
      suitecut::SimpleAgent agent(driver);
      std::string outline;
      const auto open = [&] {
        driver.call("navigate", Json{{"url", site.origin() + "/"}});
        outline = agent.call("observe", Json{{"format", "outline"}}).at("outline").as_string();
      };
      const auto ref = [&](const std::string& name) {
        const auto at = outline.find('"' + name + '"');
        const auto from = at == std::string::npos ? at : outline.find("[ref=", at);
        if (from == std::string::npos) throw std::runtime_error("No ref for " + name);
        return outline.substr(from + 5, outline.find(']', from) - from - 5);
      };
      int took = 0;
      const auto act = [&](Json arguments) {
        arguments["response"] = "outline";
        const auto start = std::chrono::steady_clock::now();
        auto result = agent.call("act", arguments);
        took = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - start)
                                    .count());
        return result;
      };
      const auto click = [&](const char* name) {
        return act(Json{{"action", "click"}, {"ref", ref(name)}});
      };
      const auto shows = [](const Json& result, const char* text) {
        return result.contains("observation") &&
               result.at("observation").at("outline").as_string().find(text) != std::string::npos;
      };
      const auto lines = [](std::initializer_list<const char*> each) {
        Json::array list;
        for (const auto* line : each) list.emplace_back(line);
        return Json(std::move(list));
      };

      open();
      auto done = click("Look");
      check("an action that starts no request is not held up by the page's polling",
            shows(done, "looked") && !done.contains("requests") && !done.contains("unsettled") &&
                took < 900,
            Json{{"ms", took}, {"result", done}});
      const int plain = took;
      done = click("Save");
      check("the observation has what the page showed once the request was answered",
            shows(done, "saved 201"), done);
      check("the request that changed something is listed, without its query",
            done.contains("requests") && done.at("requests") == lines({"POST /api/save 201"}) &&
                !done.contains("unsettled"),
            done);
      done = click("Chain");
      check("a request that follows from the first one's answer is waited for too",
            shows(done, "chained 202") && done.contains("requests") &&
                done.at("requests") == lines({"PUT /api/second 202"}),
            done);
      done = click("Break");
      check("a call that failed is listed",
            shows(done, "broken 500") && done.contains("requests") &&
                done.at("requests") == lines({"GET /api/broken 500"}),
            done);
      done = click("Beacon");
      check("a beacon is neither waited for nor listed", !done.contains("requests"), done);
      done = click("Hang");
      check("a request without an answer is reported as unsettled, and not for ever waited for",
            shows(done, "hanging") && done.contains("unsettled") &&
                done.at("unsettled") == lines({"GET /api/never"}) && took < 3500,
            Json{{"ms", took}, {"result", done}});

      open();
      done = act(Json{{"action", "fill"}, {"ref", ref("Note")}, {"value", "hello"}});
      check("a field that kept its value says so",
            done.contains("field") && done.at("field") == Json{{"kept", true}}, done);
      done = act(Json{{"action", "fill"}, {"ref", ref("Phone")}, {"value", "5551234"}});
      check("one the page reformatted gives its value",
            done.contains("field") &&
                done.at("field") == Json{{"kept", false}, {"value", "(555) 1234"}},
            done);
      done = act(Json{{"action", "type"}, {"ref", ref("Short")}, {"value", "abcdefgh"}});
      check("and one that was cut short",
            done.contains("field") && done.at("field") == Json{{"kept", false}, {"value", "abcde"}},
            done);
      done = act(Json{{"action", "type"}, {"ref", ref("Code")}, {"value", "987654"}});
      check("a password gives only its length",
            done.contains("field") && done.at("field") == Json{{"kept", false}, {"length", 4}} &&
                done.dump().find("9876") == std::string::npos,
            done);
      done = act(Json{
          {"actions", Json::array{Json{{"action", "fill"}, {"ref", ref("User")}, {"value", "ada"}},
                                  Json{{"action", "press"}, {"key", "Enter"}}}}});
      check("a sequence that ends in Enter waits for the page it leads to and what that loads",
            done.at("ok") == Json(true) && shows(done, "Welcome"), done);
      check("and lists the form's request with its own answer",
            done.contains("requests") && done.at("requests") == lines({"POST /login 303"}), done);
      check("each step of a sequence reports its field",
            done.at("results").at(0).at("field") == Json{{"kept", true}}, done);

      open();
      done = click("Handled");
      check("a link the page handles itself is not waited for as a navigation",
            shows(done, "handled") && took < 900, Json{{"ms", took}, {"result", done}});
      done = click("Route");
      check("one that leads to a route waits for what it loads", shows(done, "routed"), done);
      open();
      done = click("Nothing");
      check("a link that is answered without a page does not hold the action up", took < 1500,
            Json{{"ms", took}, {"result", done}});
      done = click("Download");
      check("nor does a download", took < 1500, Json{{"ms", took}, {"result", done}});
      done = click("Late");
      check("a page that takes its time is waited for", shows(done, "arrived"),
            Json{{"ms", took}, {"result", done}});
      open();
      done = click("New tab");
      check("a link that opens a tab does not hold the action up", took < 900,
            Json{{"ms", took}, {"result", done}});

      open();
      const auto& gone = act(Json{{"action", "click"}, {"ref", "e999"}});
      check("a ref that never was is refused unsent", gone.at("execution") == Json("notSent"));

      driver.call("navigate", Json{{"url", site.origin() + "/lists"}});
      outline = agent.call("observe", Json{{"format", "outline"}}).at("outline").as_string();
      const auto wheel = [&](Json point) {
        point["action"] = "mouse";
        point["event"] = "wheel";
        point["deltaY"] = 120;
        act(std::move(point));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return driver.call("evaluate", Json{{"expression", "[list.scrollTop, scrollY]"}});
      };
      auto scrolled = wheel(Json{{"x", 100}, {"y", 100}});
      check("a wheel at a point scrolls what is under it",
            scrolled.at(0).as_double() > 0 && scrolled.at(1).as_double() == 0, scrolled);
      const double before = scrolled.at(0).as_double();
      scrolled = wheel(Json{{"x", 600}, {"y", 400}});
      check("and at another point the page behind it",
            scrolled.at(0).as_double() == before && scrolled.at(1).as_double() > 0, scrolled);
      const double down = scrolled.at(1).as_double();
      scrolled = wheel(Json::object{});
      check("without a point it turns where the pointer is",
            scrolled.at(0).as_double() == before && scrolled.at(1).as_double() > down, scrolled);
      driver.call("evaluate", Json{{"expression", "scrollTo(0,0)"}});

      std::string essay;
      while (essay.size() < 20000) essay += "Order 4821 ships Monday; call back at 3. ";
      done = act(Json{{"action", "type"}, {"ref", ref("Essay")}, {"value", essay}});
      check("a long text is typed whole",
            done.at("ok") == Json(true) && done.contains("field") &&
                done.at("field") == Json{{"kept", true}},
            Json{{"ms", took}, {"error", done.contains("error") ? done.at("error") : Json{}}});
      std::cout << "typing " << essay.size() << " characters took " << took << " ms\n";

      done = act(Json{{"actions", Json::array{Json{{"action", "click"}, {"ref", ref("More")}},
                                              Json{{"action", "snapshot"}},
                                              Json{{"action", "wait"}, {"text", "Second"}},
                                              Json{{"action", "snapshot"}, {"query", "second"}}}}});
      check("a snapshot inside a sequence has what the step before it led to",
            done.at("ok") == Json(true) && done.at("results")
                                                   .at(1)
                                                   .at("observation")
                                                   .at("outline")
                                                   .as_string()
                                                   .find("\"Second\"") != std::string::npos,
            done);
      check("the last snapshot is the sequence's observation",
            shows(done, "\"Second\"") && !shows(done, "\"More\""), done);

      driver.call("pages", Json{{"action", "new"}, {"url", site.origin() + "/other"}});
      driver.call("pages",
                  Json{{"action", "new"}, {"incognito", true}, {"url", site.origin() + "/late"}});
      const auto open_pages = driver.call("pages", Json{{"action", "list"}}).at("pages");
      const auto listed = [&](const char* title, const char* path) {
        for (const auto& entry : open_pages.as_array())
          if (entry.contains("title") && entry.at("title") == Json(title) &&
              entry.at("url") == Json(site.origin() + path))
            return true;
        return false;
      };
      check("a list of pages gives each one's title and address",
            listed("Lists", "/lists") && listed("Other", "/other") && listed("Late", "/late"),
            open_pages);
      std::cout << "an action without requests took " << plain << " ms\n";
    }
    closing = true;
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " agent effect checks"
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
