// SPDX-License-Identifier: MIT
// Code mode against a real browser: scripts written the way an agent writes
// them run in the browser's own JavaScript engine and drive a page through
// the tools. Checks that a loop of observe, fill and click does its work in
// one run; that values, logs and errors come back as the script left them;
// that the script page is not the website and does not disturb it; that
// parallel calls, sleep and globalThis work; that a runaway script is
// stopped and the next run starts clean; and, on SuiteCut's engine with
// FFmpeg, that a script records what it does.
//
// This is the case cpp.code-mode of tests/cef, run there against the engine.
//
// usage: suitecut-native-code_mode_workflows BROWSER OUT_DIR [cef|chromium]
// FFmpeg for the recording check comes from SUITECUT_FFMPEG; without it
// that check is left out. Writes OUT_DIR/results.json.
#include "suitecut/agent_driver.hpp"
#include "suitecut/agent_tools.hpp"
#include "suitecut/code_mode.hpp"
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
using suitecut::Json;
namespace fs = std::filesystem;
namespace {
bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}
const char* const fixture =
    R"HTML(<!doctype html><meta charset="utf-8"><title>Code mode proof</title>
<style>#box{width:40px;height:40px;background:#fc3;position:absolute;top:200px;animation:m 1s linear infinite alternate}
@keyframes m{from{left:0}to{left:600px}}</style>
<h1>Orders</h1>
<label>Name <input id="name" placeholder="Your name"></label>
<button id="add">Add</button>
<ul id="list"><li>alpha</li><li>beta</li></ul><div id="box"></div>
<script>add.onclick=()=>{const li=document.createElement('li');li.textContent=document.getElementById('name').value;list.append(li);document.getElementById('name').value=''}</script>
)HTML";
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::cerr << "usage: suitecut-native-code_mode_workflows BROWSER OUT_DIR [cef|chromium]\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  const std::string backend = argc == 4 ? argv[3] : "cef";
  Json::array checks;
  bool all = true;
  const auto check = [&](const char* name, bool ok, const Json& detail = {}) {
    all = all && ok;
    Json row{{"name", name}, {"ok", ok}};
    if (!ok && !detail.is_null()) row["detail"] = detail;
    checks.emplace_back(std::move(row));
  };
  std::string failure;
  try {
    fs::create_directories(out);
    std::ofstream(out / "code-mode.html") << fixture;
    const auto url = "file://" + (out / "code-mode.html").string();
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    options.backend =
        backend == "cef" ? suitecut::BrowserBackend::cef : suitecut::BrowserBackend::chromium;
    auto browser = suitecut::Browser::launch(options);
    {
      suitecut::AgentDriver driver(browser);
      suitecut::SimpleAgent simple(driver);
      suitecut::CodeRunner runner(browser);
      const char* ffmpeg = std::getenv("SUITECUT_FFMPEG");
      if (ffmpeg && *ffmpeg) driver.set_media_tools(ffmpeg, "");
      const auto catalog = suitecut::agent_tool_catalog("core,debug,media");
      // The way suitecut-native-control answers a script: only the selected
      // groups, with the outline as what observations look like.
      const suitecut::CodeRunner::Call call = [&](const std::string& name,
                                                  const Json& arguments) -> Json {
        bool listed = false;
        for (const auto& tool : catalog.as_array())
          listed = listed || tool.at("name") == Json(name);
        if (!listed) throw std::invalid_argument("Tool is outside the selected capability groups");
        auto prepared = arguments;
        if (name == "observe" && !prepared.contains("format")) prepared["format"] = "outline";
        if ((name == "act" || name == "wait") && !prepared.contains("response"))
          prepared["response"] = "outline";
        if (name == "observe" || name == "act" || name == "wait")
          return simple.call(name, prepared);
        return driver.call(name, prepared);
      };
      const auto run = [&](const std::string& code, std::int64_t timeout = 30000) {
        return runner.run(Json{{"code", code}, {"timeoutMs", timeout}}, call);
      };
      const auto value = [&](const std::string& code) {
        const auto ran = run(code);
        if (!ran.at("ok").as_bool()) throw std::runtime_error(ran.at("error").as_string());
        return ran.at("result");
      };

      const auto published = suitecut::code_tool(catalog);
      check("the code tool carries the API of the selected groups",
            has(published.at("description").as_string(), "declare const browser: {") &&
                has(published.at("description").as_string(), "  recording(args: { fields: {"));

      auto ran = run("await browser.navigate({url: " + Json(url).dump() + R"JS(});
const names = ['gamma', 'delta', 'epsilon'];
for (const name of names) {
  const page = await browser.observe({interactive: true});
  const box = page.outline.match(/textbox.*\[ref=(e\d+)\]/)[1];
  const add = page.outline.match(/button "Add" \[ref=(e\d+)\]/)[1];
  await browser.act({actions: [{action: 'fill', ref: box, value: name},
                               {action: 'click', ref: add}], response: 'none'});
  console.log('added', name, {n: names.indexOf(name)});
}
console.warn('done');
const items = (await browser.read()).text.split('\n').map(line => line.trim())
  .filter(line => /^(alpha|beta|gamma|delta|epsilon)$/.test(line));
return {items, count: await browser.get({kind: 'count', selector: '#list li'})};)JS");
      check("a loop of observe, fill and click runs in one call",
            ran.at("ok") == Json(true) &&
                ran.at("result") ==
                    Json{{"items", Json::array{"alpha", "beta", "gamma", "delta", "epsilon"}},
                         {"count", 5}},
            ran);
      check("the run reports its tool calls", ran.at("calls") == Json(9), ran.at("calls"));
      check("console lines come back in order",
            ran.at("logs") == Json(Json::array{"added gamma {\"n\":0}", "added delta {\"n\":1}",
                                               "added epsilon {\"n\":2}", "warn: done"}),
            ran.at("logs"));

      const auto where = value(
          "return {href: location.href, add: document.getElementById('add') === null, "
          "title: await browser.get({kind: 'title'}), pages: (await "
          "browser.pages()).pages.length};");
      check("the script runs in an empty page, not in the website",
            where.at("href") == Json("about:blank") && where.at("add") == Json(true) &&
                where.at("title") == Json("Code mode proof"),
            where);
      check("the script page is not one of the agent's pages", where.at("pages") == Json(1), where);
      const auto alive = value(R"JS(return await browser.evaluate({expression:
        "(async()=>{let n=0;const t=performance.now();while(performance.now()-t<400){" +
        "await new Promise(r=>requestAnimationFrame(r));n++}return [document.visibilityState,n]})()"});)JS");
      check("the website stays visible and keeps painting while a script runs",
            alive.at(0) == Json("visible") && alive.at(1).as_int() >= 5, alive);

      ran =
          run("const limit = 3;\nfunction inner() { throw new TypeError('bad ' + limit); }\n"
              "console.log('before');\ninner();");
      check("an uncaught error ends the run with its message, place and logs",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "TypeError: bad 3") &&
                has(ran.at("error").as_string(), "at inner (code:2:") &&
                ran.at("logs") == Json(Json::array{"before"}) && !ran.contains("result"),
            ran);
      ran =
          run("async function reader() {\n  return await browser.get({kind: 'unsupported'});\n}\n"
              "await reader();");
      check("a tool that fails throws in the script, at the call",
            ran.at("ok") == Json(false) && ran.at("calls") == Json(1) &&
                has(ran.at("error").as_string(), "at reader (code:2:"),
            ran);
      check("and the script can catch it and go on",
            value("try { await browser.get({kind: 'unsupported'}); } catch (error) {"
                  " return [error instanceof Error, await browser.get({kind: 'title'})]; }") ==
                Json(Json::array{true, "Code mode proof"}));
      ran = run("await browser.act({action: 'click', ref: 'e999'});\nconsole.log('went on');");
      check("an act that fails ends a script that does not look at its answer",
            ran.at("ok") == Json(false) && ran.at("logs").as_array().empty() &&
                has(ran.at("error").as_string(), "act failed") &&
                has(ran.at("error").as_string(), "execution: notSent") &&
                has(ran.at("error").as_string(), "at code:1:"),
            ran);
      const auto caught = value(
          "try { await browser.wait({text: 'never there', timeoutMs: 300}); } catch (error) {"
          " return [error instanceof Error, error.code, error.result.ok, "
          "error.result.effect]; }");
      check("and one that catches it has the code and the whole answer",
            caught == Json(Json::array{true, "conditionUnconfirmed", false, "unconfirmed"}),
            caught);
      check("a page's own ok:false is a value",
            value("return await browser.evaluate({expression: '({ok: false})'});") ==
                Json{{"ok", false}});
      ran = run("await browser.network({fields: {action: 'routes'}});");
      check("a tool outside the selected groups is refused",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "outside the selected"),
            ran);
      ran = run("return await browser.code({code: 'return 1'});");
      check("a script cannot start another run",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "another run"), ran);
      ran = run("const = 1;");
      check("code that does not parse is a failed run",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "SyntaxError") &&
                ran.at("calls") == Json(0),
            ran);
      ran = run("const a = {}; a.self = a; return a;");
      check("a value that is not JSON is a failed run",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "not JSON"), ran);
      check("no return value is null", value("await browser.get({kind: 'title'});").is_null());
      check("values keep their JSON types",
            value("return {n: 1.5, i: 7, t: true, z: null, s: 'x', a: [1, [2]], u: undefined};") ==
                Json{{"n", 1.5},
                     {"i", 7},
                     {"t", true},
                     {"z", Json{}},
                     {"s", "x"},
                     {"a", Json::array{1, Json::array{2}}}});

      const auto parallel = value(
          "const all = await Promise.all([browser.get({kind: 'title'}), browser.get({kind: 'url'}),"
          " browser.get({kind: 'count', selector: 'li'})]); return all;");
      check("calls made together all resolve",
            parallel.at(0) == Json("Code mode proof") &&
                has(parallel.at(1).as_string(), "code-mode") && parallel.at(2) == Json(5),
            parallel);
      const auto unawaited = value(
          "const page = await browser.observe({interactive: true});\n"
          "const box = page.outline.match(/textbox.*\\[ref=(e\\d+)\\]/)[1];\n"
          "browser.act({action: 'fill', ref: box, value: 'left behind', response: 'none'});");
      check("a call the script did not wait for still runs before the run ends",
            unawaited.is_null() &&
                driver.call("get", Json{{"kind", "value"}, {"selector", "#name"}}) ==
                    Json("left behind"));
      const std::string text =
          "caf\xC3\xA9 \xE6\x9D\xB1\xE4\xBA\xAC \xF0\x9F\x98\x80 \"quoted\" \\ <b>";
      check("text of every kind survives the round trip",
            value("const page = await browser.observe({interactive: true});\n"
                  "const box = page.outline.match(/textbox.*\\[ref=(e\\d+)\\]/)[1];\n"
                  "await browser.act({action: 'fill', ref: box, value: " +
                  Json(text).dump() +
                  ", response: 'none'});\n"
                  "return await browser.get({kind: 'value', selector: '#name'});") == Json(text));
      const auto shot = value(
          "const shot = await browser.observe({mode: 'screenshot'});\n"
          "return {type: shot.mimeType, size: shot.base64.length, "
          "png: atob(shot.base64.slice(0, 8)).slice(1, 4)};");
      check("a screenshot passes through a script whole",
            shot.at("type") == Json("image/png") && shot.at("size").as_int() > 1000 &&
                shot.at("png") == Json("PNG"),
            shot);

      const auto before = std::chrono::steady_clock::now();
      const auto slept = value("const t = Date.now(); await sleep(300); return Date.now() - t;");
      check("sleep waits",
            slept.as_int() >= 290 &&
                std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(290),
            slept);
      value("globalThis.kept = (globalThis.kept || 0) + 1;");
      check("globalThis lasts from one run to the next",
            value("return ++globalThis.kept;") == Json(2));

      ran = run("console.log('spinning'); for (;;) {}", 1500);
      check("a script that never ends is stopped at its deadline",
            ran.at("ok") == Json(false) && ran.at("timedOut") == Json(true) &&
                ran.at("durationMs").as_int() < 10000,
            ran);
      ran =
          run("await browser.act({action: 'press', key: 'Tab', response: 'none'});\n"
              "console.log('pressed'); await new Promise(() => {});",
              1500);
      check("a script that waits for ever keeps its logs and calls when stopped",
            ran.at("timedOut") == Json(true) && ran.at("calls") == Json(1) &&
                ran.at("logs") == Json(Json::array{"pressed"}),
            ran);
      ran =
          run("globalThis.kept = 5; const title = await browser.get({kind: 'title'});\n"
              "location.href = 'about:blank?elsewhere';\nawait sleep(600);\n"
              "return await browser.get({kind: 'title'});");
      check("code that navigates its own page ends the run there",
            ran.at("ok") == Json(false) && ran.at("calls") == Json(1) &&
                has(ran.at("error").as_string(), "browser.navigate") && !ran.contains("timedOut"),
            ran);
      ran = run("globalThis.kept = 6; location.reload(); await sleep(600); return 1;");
      check("and so does code that reloads it",
            ran.at("ok") == Json(false) && has(ran.at("error").as_string(), "browser.navigate"),
            ran);
      ran = run("setTimeout(() => { location.href = 'about:blank?later'; }, 50); return 'done';");
      // Once that navigation has happened: a run that started before it would be ended by it.
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      const auto restarted = run("await sleep(300); return typeof globalThis.kept;");
      check("a run that follows one which left the page as its last act starts in a new page",
            ran.at("result") == Json("done") && restarted.at("ok") == Json(true) &&
                restarted.at("result") == Json("undefined"),
            restarted);
      ran = run("console.log(browser, {browser}); return JSON.stringify(browser);");
      check("the browser object can be logged without calling a tool",
            ran.at("ok") == Json(true) && ran.at("calls") == Json(0) &&
                ran.at("result") == Json("{}"),
            ran);
      const auto after =
          value("return [typeof globalThis.kept, await browser.get({kind: 'title'})];");
      check("the next run starts in a new page and still reaches the website",
            after == Json(Json::array{"undefined", "Code mode proof"}), after);
      check("the website was not disturbed by any of it",
            driver.call("evaluate", Json{{"expression", "document.visibilityState"}}) ==
                Json("visible"));

      if (backend == "cef" && ffmpeg && *ffmpeg) {
        const auto video = out / "code-mode.webm";
        fs::remove(video);
        const auto recorded =
            value("await browser.recording({fields: {action: 'start', path: " +
                  Json(video.string()).dump() +
                  ", fps: 30}});\n"
                  "const state = (await browser.recording({fields: {action: 'status'}})).phase;\n"
                  "await sleep(1200);\n"
                  "const done = await browser.recording({fields: {action: 'stop'}});\n"
                  "return {state, path: done.path, frames: done.outputFrames, "
                  "idle: (await browser.recording({fields: {action: 'status'}})).phase};");
        std::error_code error;
        check("a script records the page it drives",
              recorded.at("state") == Json("recording") &&
                  recorded.at("path") == Json(video.string()) &&
                  recorded.at("frames").as_double() >= 10 && recorded.at("idle") == Json("idle") &&
                  fs::file_size(video, error) > 1000,
              recorded);
      }
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"backend", backend}, {"checks", checks}};
  if (!failure.empty()) report["failure"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  for (const auto& row : checks)
    if (!row.at("ok").as_bool()) std::cerr << "FAIL " << row.dump() << '\n';
  if (!failure.empty()) std::cerr << "FAIL " << failure << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " code mode checks on " << backend
            << '\n';
  return all ? 0 : 1;
}
