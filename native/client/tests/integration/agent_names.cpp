// SPDX-License-Identifier: MIT
// What an agent can name instead of reading a ref first, against a real browser: a control by its
// role and name, where it is, a page or a panel that an earlier step brings, and what happens when
// a name fits several. The page records what it was asked to do, so "nothing was sent" is checked
// against that. Refs are checked too: looking at one part of the page, or at another tab, must
// leave the refs of the rest good.
//
// This is the case cpp.agent-names of tests/cef, run there against the engine.
//
// usage: suitecut-native-agent_names BROWSER OUT_DIR [cef|chromium|firefox]
// Writes OUT_DIR/results.json.
#include "suitecut/agent_driver.hpp"
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
using suitecut::Json;
namespace fs = std::filesystem;
namespace {
const char* const fixture = R"HTML(<!doctype html><meta charset="utf-8"><title>Names</title>
<header><label>Search <input id="find"></label><button data-hit="search">Go</button></header>
<main>
<section aria-label="Invoices"><button data-hit="approve invoice">Approve</button></section>
<section aria-label="Refunds"><button data-hit="approve refund">Approve</button></section>
<button data-hit="draft">Save as draft</button><button data-hit="save">Save</button>
<button hidden data-hit="hidden delete">Delete</button><button data-hit="delete">Delete</button>
<button data-hit="reject">Reject this claim</button>
<table><tr><th scope="row">EX-2</th><td>Taxi</td><td><button data-hit="open 2">Open</button></td></tr>
<tr><th scope="row">EX-21</th><td>Hotel</td><td><button data-hit="open 21">Open</button></td></tr></table>
<h2>Monday</h2><div><button data-hit="book monday">Book</button></div>
<h2>Tuesday</h2><div><button data-hit="book tuesday">Book</button></div>
<label>Email <input id="mail"></label><button data-hit="email button">Email</button>
<button id="slow">Load</button><div id="late"></div>
<ul id="cards"><li draggable="true" tabindex="0" id="a">Card A</li><li draggable="true" tabindex="0" id="b">Card B</li></ul>
<ul id="board"><li draggable="true" class="card">Alpha</li><li draggable="true" class="card">Beta</li></ul>
<p id="when"><span>10:32 </span><span>→ 12:05</span></p>
<details id="more"><summary>  Delivery <b>options</b></summary><button data-hit="express">Express</button>
<details><summary><input type="password" value="hunter2" aria-label="Key"> Inner</summary>Deep</details></details>
<details><summary role="link">Terms</summary>All of them</details><summary>Stray</summary>
<ul><li id="many"><span>Archive view</span> <span>Medium</span> <span>Ravi</span></li></ul>
<div id="redrawn"></div>
<div id="opts"><label><input type="checkbox">Gift</label>
<label>Ship <select><option>Slow<option>Fast</select></label></div>
<button id="redraw">Redraw</button>
<div contenteditable="true" role="textbox" aria-label="Brief"><p>Launch date: TBD</p><p>Budget: TBD</p></div>
<button id="drop1">Remove one</button><button id="drop2">Remove two</button><p id="left"></p>
<div id="steps"><button id="next">Next claim</button><p>Claim 1</p></div>
<a href="names-2.html">Second page</a>
</main>
<script>
window.hits=[];
addEventListener('click',e=>{const b=e.target.closest('[data-hit]');if(b)hits.push(b.dataset.hit)});
slow.onclick=()=>setTimeout(()=>{late.innerHTML='<button data-hit="late">Continue</button>'},400);
drop1.onclick=drop2.onclick=e=>{const ok=confirm('Remove?');left.textContent+=e.target.id+ok+' '};
// Redraw puts new elements in the place of the old ones, as a framework's re-render does.
redraw.onclick=()=>{for(const part of [board,opts])part.innerHTML=part.innerHTML};
board.addEventListener('dragover',e=>e.preventDefault());let held;
board.addEventListener('dragstart',e=>{held=e.target});
board.addEventListener('drop',e=>{hits.push(held.textContent+'>'+e.target.textContent)});
const box=on=>{redrawn.innerHTML='<label><input type="checkbox"'+(on?' checked':'')+'>Notify</label>';
redrawn.querySelector('input').onclick=()=>box(!on)};box(true);
many.onclick=()=>hits.push('many');
let claim=1;
const draw=()=>{steps.innerHTML='<button id="next">Next claim</button><p>Claim '+claim+'</p>';
next.onclick=()=>{next.disabled=true;setTimeout(()=>{claim++;draw()},120)}};draw();
</script>)HTML";
const char* const second = R"HTML(<!doctype html><meta charset="utf-8"><title>Second</title>
<h1>Second page</h1><label>Note <input id="note"></label>
<button onclick="document.title='Sent '+note.value">Send</button>)HTML";
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::cerr << "usage: suitecut-native-agent_names BROWSER OUT_DIR [cef|chromium|firefox]\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  const std::string backend = argc == 4 ? argv[3] : "cef";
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
    std::ofstream(out / "names.html") << fixture;
    std::ofstream(out / "names-2.html") << second;
    const auto url = "file://" + (out / "names.html").string();
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    options.hold_dialogs = options.dialogs_end_commands = backend == "cef";
    options.backend = backend == "cef"        ? suitecut::BrowserBackend::cef
                      : backend == "chromium" ? suitecut::BrowserBackend::chromium
                                              : suitecut::BrowserBackend::firefox;
    auto browser = suitecut::Browser::launch(options);
    {
      suitecut::AgentDriver driver(browser);
      suitecut::SimpleAgent agent(driver);
      driver.call("navigate", Json{{"url", url}});
      const auto hits = [&] {
        return driver.call("evaluate", Json{{"expression", "hits.splice(0).join()"}}).as_string();
      };
      const auto act = [&](const char* action, const std::string& ref, Json more = Json::object{}) {
        more["action"] = action;
        more["ref"] = ref;
        more["response"] = "none";
        return agent.call("act", more);
      };
      const auto message = [](const Json& result) {
        return result.contains("error") ? result.at("error").at("message").as_string()
                                        : std::string{};
      };
      // Each name, and the one control it must reach.
      const std::pair<const char*, const char*> single[]{
          {"button \"Save\"", "save"},
          {"\"Save\"", "save"},
          {"Save", "save"},
          {"button Save", "save"},
          {"button \"save\"", "save"},
          {"button \"Delete\"", "delete"},
          {"button \"Approve\" in \"Refunds\"", "approve refund"},
          {"button \"Approve\" in region \"Invoices\"", "approve invoice"},
          {"Approve in Refunds", "approve refund"},
          {"button \"Open\" in \"EX-2\"", "open 2"},
          {"button \"Open\" in row \"EX-21\"", "open 21"},
          {"button \"Open\" in \"Hotel\"", "open 21"},
          {"button \"Book\" in \"Tuesday\"", "book tuesday"},
          {"button \"Book\" in \"Monday\"", "book monday"}};
      for (const auto& [name, hit] : single) {
        const auto done = act("click", name);
        const auto got = hits();
        check(std::string("clicks ") + name,
              done.at("ok") == Json(true) && got == hit && !done.contains("matched"),
              Json{{"got", got}, {"result", done}});
      }
      auto done = act("click", "button \"Reject\"");
      check("a name that is part of only one control's name reaches it, and says which",
            hits() == "reject" && done.contains("matched") &&
                done.at("matched").as_string().starts_with("button \"Reject this claim\" [ref="),
            done);
      done = act("fill", "\"Email\"", Json{{"value", "ada@example.com"}});
      check("a fill passes over the button of the same name",
            done.at("ok") == Json(true) &&
                driver.call("evaluate", Json{{"expression", "mail.value"}}) ==
                    Json("ada@example.com"),
            done);
      // Several, and none: nothing is sent, and the refs given in the error work.
      done = act("click", "button \"Approve\"");
      check("two controls of one name: neither is clicked, and both are listed with their place",
            done.at("ok") == Json(false) && done.at("execution") == Json("notSent") &&
                done.at("error").at("code") == Json("ambiguous") && hits().empty() &&
                message(done).find("in region \"Invoices\"") != std::string::npos &&
                message(done).find("in region \"Refunds\"") != std::string::npos,
            done);
      const auto told = message(done);
      const auto from = told.rfind("[ref=") + 5;
      done = act("click", told.substr(from, told.find(']', from) - from));
      check("and a ref from that list works", hits() == "approve refund", done);
      done = act("click", "button \"Approve\" in \"Payroll\"");
      check("a place that is not there finds nothing, and says where the name is",
            done.at("error").at("code") == Json("notFound") && hits().empty() &&
                message(done).find("there is button \"Approve\"") != std::string::npos,
            done);
      done = act("click", "button \"Book\" in \"EX-2\"");
      check("a control elsewhere is not taken for one in the place",
            done.at("ok") == Json(false) && hits().empty(), done);
      // A sequence goes on to what its earlier steps bring.
      done = agent.call(
          "act", Json{{"response", "none"},
                      {"actions",
                       Json::array{Json{{"action", "click"}, {"ref", "button \"Load\""}},
                                   Json{{"action", "click"}, {"ref", "button \"Continue\""}}}}});
      check("a step waits for the control an earlier step brings",
            done.at("ok") == Json(true) && hits() == "late", done);
      const Json next{{"action", "click"}, {"ref", "button \"Next claim\""}};
      done = agent.call("act", Json{{"response", "none"}, {"actions", Json::array{next, next}}});
      const auto claimed = agent.call("wait", Json{{"text", "Claim 3"}, {"response", "none"}});
      check("the same name twice is the control each page then has",
            done.at("ok") == Json(true) && claimed.at("ok") == Json(true), done);
      done = agent.call("act", Json{{"action", "drag"},
                                    {"source", "\"Card A\""},
                                    {"target", "\"Card B\""},
                                    {"response", "none"}});
      check("a drag takes names", done.at("ok") == Json(true), done);
      done = agent.call("wait", Json{{"ref", "button \"Save\""}, {"state", "enabled"}});
      check("and so does a wait", done.at("ok") == Json(true), done);
      done = act("click", "text \"Launch date: TBD\"");
      check("text in an editor can be clicked, and takes the caret",
            done.at("ok") == Json(true) &&
                driver.call("evaluate",
                            Json{{"expression", "getSelection().anchorNode.textContent"}}) ==
                    Json("Launch date: TBD"),
            done);
      done = act("click", "text \"Archive view Medium Ravi\"");
      check("a line the outline puts together names its element", hits() == "many", done);
      done = agent.call("wait", Json{{"text", "10:32 → 12:05"}, {"timeoutMs", 3000}});
      check("and a wait finds such a line", done.at("ok") == Json(true), done);
      done = act("uncheck", "checkbox \"Notify\"");
      check("a box the page draws anew when it is clicked counts as unticked",
            (backend != "cef" || done.at("ok") == Json(true)) &&
                driver.call("evaluate",
                            Json{{"expression", "redrawn.querySelector('input').checked"}}) ==
                    Json(false),
            done);
      if (backend == "cef") {
        // Each of these opens a dialog; the next step answers it.
        const Json yes{{"action", "dialog"}, {"accept", true}},
            no{{"action", "dialog"}, {"accept", false}};
        done = agent.call(
            "act",
            Json{{"response", "none"},
                 {"actions",
                  Json::array{Json{{"action", "click"}, {"ref", "button \"Remove one\""}}, yes,
                              Json{{"action", "click"}, {"ref", "button \"Remove two\""}}, no}}});
        agent.call("wait", Json{{"text", "drop2false"}, {"response", "none"}});
        const auto removed = driver.call("evaluate", Json{{"expression", "left.textContent"}});
        check("a sequence answers the dialogs its own steps open",
              done.at("ok") == Json(true) && removed == Json("drop1true drop2false ") &&
                  done.at("execution") == Json("completed"),
              Json{{"left", removed}, {"result", done}});
      }
      // Refs of the rest of the page outlast a look at one part of it.
      const auto outline = agent.call("observe", Json{{"format", "outline"}}).at("outline");
      const auto ref_of = [&](const std::string& line) {
        const auto& text = outline.as_string();
        const auto at = text.find(line + " [ref=") + line.size() + 6;
        return text.substr(at, text.find(']', at) - at);
      };
      const auto go = ref_of("button \"Go\""), save = ref_of("button \"Save\"");
      // A re-render replaces what refs named: every action follows, and says at once when it
      // cannot.
      const auto gift = ref_of("checkbox \"Gift\""), ship = ref_of("combobox \"Ship\"");
      const auto quick = [&](const Json& call) {
        const auto began = std::chrono::steady_clock::now();
        auto result = agent.call("act", call);
        result["ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - began)
                           .count();
        return result;
      };
      act("click", "button \"Redraw\"");
      done = quick(Json{{"action", "check"}, {"ref", gift}, {"response", "none"}});
      check("a check follows its box through a re-render",
            done.at("ok") == Json(true) && done.at("ms").as_int() < 2500, done);
      act("click", "button \"Redraw\"");
      done = quick(Json{{"action", "select"},
                        {"ref", ship},
                        {"values", Json::array{"Fast"}},
                        {"response", "none"}});
      check("and so does a select", done.at("ok") == Json(true) && done.at("ms").as_int() < 2500,
            done);
      done = quick(Json{{"action", "drag"},
                        {"source", "\"Alpha\""},
                        {"target", "\"Beta\""},
                        {"response", "none"}});
      check("a drag drops one thing on the other",
            done.at("ok") == Json(true) && hits() == "Alpha>Beta", done);
      driver.call("evaluate", Json{{"expression", "opts.innerHTML=''"}});
      done = quick(Json{{"action", "select"},
                        {"ref", ship},
                        {"values", Json::array{"Slow"}},
                        {"response", "none"}});
      check("a select whose list is gone says so at once",
            done.at("ok") == Json(false) && done.at("ms").as_int() < 2500 &&
                (backend != "cef" || done.at("error").at("code") == Json("staleReference")),
            done);
      // The summary of a details element is what opens it.
      const auto page_now = [&] {
        return agent.call("observe", Json{{"format", "outline"}}).at("outline").as_string();
      };
      const auto closed = page_now();
      const auto at = closed.find("button \"Delivery options\" [ref=e");
      check("a details summary is a control that says whether it is open",
            at != std::string::npos &&
                closed.substr(at, closed.find('\n', at) - at).find("[expanded=false]") !=
                    std::string::npos &&
                closed.find("Express") == std::string::npos,
            closed);
      check("one its author made a link stays a link, and one outside a details is text",
            closed.find("link \"Terms\" [ref=e") != std::string::npos &&
                closed.find("\"Stray\" [ref=") == std::string::npos &&
                closed.find("Stray") != std::string::npos,
            closed);
      const auto ref_at = closed.find("[ref=", at) + 5;
      done = act("click", closed.substr(ref_at, closed.find(']', ref_at) - ref_at));
      const auto opened = page_now();
      check("a click by its ref opens it",
            done.at("ok") == Json(true) &&
                opened.find("button \"Delivery options\"") != std::string::npos &&
                opened.find("button \"Express\"") != std::string::npos &&
                driver.call("evaluate", Json{{"expression", "more.open"}}) == Json(true),
            opened);
      check(
          "a password in a summary stays out of its name",
          opened.find("Inner") != std::string::npos && opened.find("hunter2") == std::string::npos,
          opened);
      done = act("click", "button \"Delivery options\"");
      check("and one by its name closes it",
            done.at("ok") == Json(true) &&
                driver.call("evaluate", Json{{"expression", "more.open"}}) == Json(false),
            done);
      agent.call("observe", Json{{"format", "outline"}, {"scope", "table"}});
      done = act("click", go);
      check("a ref outside the part looked at last still works", hits() == "search", done);
      driver.call("pages", Json{{"action", "new"}, {"url", "about:blank"}});
      agent.call("observe");
      driver.call("evaluate", Json{{"expression", "1"}});
      const auto listed = driver.call("pages");
      int other = 0;
      for (const auto& each : listed.at("pages").as_array())
        if (each.at("pageId") != listed.at("activePageId"))
          other = static_cast<int>(each.at("pageId").as_int());
      done = agent.call(
          "act", Json{{"response", "none"},
                      {"actions",
                       Json::array{Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", other}},
                                   Json{{"action", "click"}, {"ref", save}}}}});
      check("and so does one of a tab gone back to, in the same sequence",
            done.at("ok") == Json(true) && hits() == "save", done);
      done = agent.call(
          "act",
          Json{{"response", "outline"},
               {"actions",
                Json::array{Json{{"action", "click"}, {"ref", "link \"Second page\""}},
                            Json{{"action", "fill"}, {"ref", "textbox \"Note\""}, {"value", "hi"}},
                            Json{{"action", "click"}, {"ref", "button \"Send\""}}}}});
      check("a sequence goes on across pages",
            done.at("ok") == Json(true) &&
                driver.call("evaluate", Json{{"expression", "document.title"}}) == Json("Sent hi"),
            done);
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"backend", backend}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " agent name checks on " << backend
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
