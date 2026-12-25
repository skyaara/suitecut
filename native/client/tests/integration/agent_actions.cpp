// SPDX-License-Identifier: MIT
// What the agent's act says about an action, against a real browser: why one
// that did not happen did not (the control covered, disabled, moving, read
// only, gone), that it says so as notSent and not as an unknown outcome, and
// that a page a dialog has stopped takes no input until the dialog has its
// answer. The page records every event it gets, so "notSent" is checked
// against what the page saw.
//
// This is the case cpp.agent-actions of tests/cef, run there against the engine.
//
// usage: suitecut-native-agent_actions BROWSER OUT_DIR [cef|chromium|firefox]
// The reasons are the engine's own (cef); with another browser only what every
// backend knows is checked. Writes OUT_DIR/results.json.
#include "suitecut/agent_driver.hpp"
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
using suitecut::Json;
namespace fs = std::filesystem;
namespace {
const char* const fixture = R"HTML(<!doctype html><meta charset="utf-8"><title>Actions</title>
<style>button,input,select{display:block;margin:6px}
#wrap{position:relative;width:200px;height:40px}
#lid{position:absolute;inset:0;background:#0003}
#mover{position:absolute;top:400px;animation:m .4s linear infinite alternate}
@keyframes m{from{left:0}to{left:600px}}</style>
<button id="plain">Plain</button>
<button id="off" disabled>Off</button>
<div id="wrap"><button id="under">Under</button><div id="lid"></div></div>
<button id="mover">Mover</button>
<label>Fixed <input id="fixed" readonly value="set"></label>
<label>Name <input id="name"></label>
<label>Size <select id="size"><option>Small<option>Large<option disabled>Huge<optgroup label="Special"><option>Kids</optgroup></select></label>
<div id="custom" role="combobox" aria-label="Colour" aria-expanded="false" tabindex="0">Red</div>
<button id="ask">Ask</button>
<button id="later">Later</button>
<button id="gone">Gone</button>
<button id="unfold">Open</button><div id="host"></div>
<button id="twice">Twice</button>
<table role="grid" aria-label="Budget"><tr><td role="gridcell" id="cell" tabindex="0"
aria-label="Q4 Cloud">$11,000</td><td role="gridcell">Input</td></tr></table>
<script>
window.seen=[];
unfold.onclick=()=>{host.innerHTML='<div role="dialog" aria-label="Edit"><button>Save</button></div>';
host.querySelector('button').onclick=()=>{host.innerHTML='<p>Saved it</p>'}};
for (const type of ['pointerdown','click','keydown','beforeinput','input','change'])
  addEventListener(type,e=>seen.push(type+':'+(e.target.id||e.target.tagName)),true);
ask.onclick=()=>{window.answer=confirm('Sure?')};
twice.onclick=async()=>{const n=prompt('Which?');await fetch('data:,x');alert('Done '+n);
window.answer=n};
cell.ondblclick=()=>{window.answer='edited'};
later.onclick=()=>setTimeout(()=>{window.answer=confirm('Later?')},150);
</script>)HTML";
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::cerr << "usage: suitecut-native-agent_actions BROWSER OUT_DIR [cef|chromium|firefox]\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  const std::string backend = argc == 4 ? argv[3] : "cef";
  const bool engine = backend == "cef";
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
    std::ofstream(out / "actions.html") << fixture;
    const auto url = "file://" + (out / "actions.html").string();
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    options.hold_dialogs = options.dialogs_end_commands = engine;
    options.backend = engine                  ? suitecut::BrowserBackend::cef
                      : backend == "chromium" ? suitecut::BrowserBackend::chromium
                                              : suitecut::BrowserBackend::firefox;
    auto browser = suitecut::Browser::launch(options);
    {
      suitecut::AgentDriver driver(browser);
      suitecut::SimpleAgent agent(driver);
      const auto page = browser.main_page();
      driver.call("navigate", Json{{"url", url}});
      const auto observed = [&] {
        return agent.call("observe", Json{{"format", "outline"}}).at("outline").as_string();
      };
      const auto compact = agent.call("observe", Json{{"format", "compact"}});
      const auto offers = [&](const char* name, const char* action) {
        for (const auto& control : compact.at("controls").as_array())
          if (control.contains("name") && control.at("name") == Json(name))
            for (const auto& each : control.at("actions").as_array())
              if (each == Json(action)) return true;
        return false;
      };
      check("select is offered for a <select>, which takes no typing",
            offers("Size", "select") && !offers("Size", "fill"), compact.at("controls"));
      check("and not for a combobox the page built",
            offers("Colour", "click") && !offers("Colour", "select"), compact.at("controls"));
      auto outline = observed();
      const auto ref = [&](const std::string& name) {
        const auto at = outline.find('"' + name + '"');
        const auto from = at == std::string::npos ? at : outline.find("[ref=", at);
        if (from == std::string::npos) throw std::runtime_error("No ref for " + name);
        return outline.substr(from + 5, outline.find(']', from) - from - 5);
      };
      const auto act = [&](const char* action, const std::string& name, Json more = Json::object{},
                           int timeout = 900) {
        Json arguments{
            {"action", action}, {"ref", ref(name)}, {"timeoutMs", timeout}, {"response", "none"}};
        for (const auto& [key, value] : more.as_object()) arguments[key] = value;
        return agent.call("act", arguments);
      };
      check("a <select> lists its options on one line, those in a group too",
            outline.find("[selected=\"Small\"]\n") != std::string::npos &&
                outline.find("- options \"Small\", \"Large\", \"Huge\" [disabled]\n") !=
                    std::string::npos &&
                outline.find("- group \"Special\"\n") != std::string::npos &&
                outline.find("- options \"Kids\"") != std::string::npos,
            outline);
      const auto unsent = [](const Json& result) {
        return !result.at("ok").as_bool() && result.at("execution") == Json("notSent") &&
               result.at("delivered") == Json(false);
      };
      const auto seen = [&] { return page.evaluate("seen.splice(0).join(' ')").as_string(); };

      // An action that could not begin.
      seen();
      const auto refused = [&](const char* what, const Json& result, const char* code) {
        const auto events = seen();
        check(std::string(what) + ": notSent, and the page saw no input",
              unsent(result) && events.empty(), Json{{"result", result}, {"events", events}});
        check(
            std::string(what) + ": says " + code,
            // One that never holds still can also run out of time between two looks at it.
            (result.at("error").at("code") == Json(code) ||
             (code == std::string("moving") && result.at("error").at("code") == Json("timeout"))) &&
                !result.at("error").at("recovery").as_string().empty(),
            result);
      };
      if (engine) {
        refused("a click on a disabled button", act("click", "Off"), "disabled");
        const auto covered = act("click", "Under");
        refused("a click on a covered button", covered, "covered");
        check("what covers it is named",
              covered.at("error").contains("waitingFor") &&
                  covered.at("error").at("waitingFor").as_string().find("lid") != std::string::npos,
              covered);
        refused("a click on a moving button", act("click", "Mover"), "moving");
        refused("filling a read-only field", act("fill", "Fixed", Json{{"value", "x"}}),
                "readOnly");
        // The client waits only a moment past a short limit. When a busy machine
        // makes the engine's answer later than that, there is none to check.
        const auto answered = [&](auto&& action) {
          Json result;
          for (int tries = 0; tries < 6; ++tries) {
            result = action();
            const auto& error = result.at("error");
            if (!error.contains("cause") || error.at("cause") != Json("Native request timed out"))
              break;
          }
          return result;
        };
        // Wherever in a look at the field the time runs out.
        Json::array uncertain;
        for (int more = 0; more < 12; ++more) {
          const auto result =
              answered([&] { return act("fill", "Fixed", Json{{"value", "x"}}, 150 + 7 * more); });
          if (!unsent(result)) uncertain.push_back(result);
        }
        check("and so it is whenever its time runs out", uncertain.empty() && seen().empty(),
              Json(uncertain));
        refused("choosing an option that is not there",
                act("select", "Size", Json{{"values", Json::array{Json("Giant")}}}),
                "optionMissing");
        uncertain.clear();
        for (int more = 0; more < 12; ++more) {
          const auto result = answered([&] {
            return act("select", "Size", Json{{"values", Json::array{Json("Giant")}}},
                       150 + 7 * more);
          });
          if (!unsent(result)) uncertain.push_back(result);
        }
        check("and so it is for an option, whenever its time runs out",
              uncertain.empty() && seen().empty(), Json(uncertain));
        refused("choosing an option that is disabled",
                act("select", "Size", Json{{"values", Json::array{Json("Huge")}}}),
                "optionDisabled");
      }
      page.evaluate("gone.remove()");
      refused("a click on an element that left the page", act("click", "Gone"), "staleReference");

      // One that happened still says so.
      auto done = act("click", "Plain", Json::object{}, 5000);
      check("a click that lands is delivered",
            done.at("delivered") == Json(true) && seen().find("click:plain") != std::string::npos,
            done);
      done = act("fill", "Name", Json{{"value", "Ada"}}, 5000);
      check("and so is a fill",
            done.at("delivered") == Json(true) &&
                page.evaluate("document.getElementById('name').value") == Json("Ada"),
            done);

      // A part of the page that an action removes: the reply shows the page, not a time limit.
      const auto part = [&](const char* scope) {
        act("click", "Open", Json::object{}, 5000);
        return agent.call("observe",
                          Json{{"format", "outline"}, {"scope", scope}, {"timeoutMs", 1500}});
      };
      outline = part("[role=dialog]").at("outline").as_string();
      auto left = agent.call("act", Json{{"action", "click"},
                                         {"ref", ref("Save")},
                                         {"response", "outline"},
                                         {"timeoutMs", 5000}});
      check("after an action the reply shows the page once the part looked at is gone",
            left.contains("observation") &&
                left.at("observation").at("outline").as_string().find("Saved it") !=
                    std::string::npos,
            left);
      outline = observed();
      outline = part("[role=dialog]").at("outline").as_string();
      left = agent.call(
          "act", Json{{"actions", Json::array{Json{{"action", "click"}, {"ref", ref("Save")}},
                                              Json{{"action", "wait"}, {"text", "Saved it"}}}},
                      {"timeoutMs", 5000}});
      check("and a wait looks for its text there", left.at("ok") == Json(true), left);
      outline = observed();
      const auto nowhere = part("#nowhere");
      check("a scope that matches nothing is said to match nothing",
            nowhere.at("ok") == Json(false) && nowhere.at("error").at("message").as_string().find(
                                                   "matches the scope") != std::string::npos,
            nowhere);
      outline = observed();
      page.evaluate("host.innerHTML='';seen=[]");

      if (engine) {
        // A dialog the action opened stops the page inside the action's own handler.
        const auto asked = act("click", "Ask", Json::object{}, 1500);
        check("a click whose handler opens a dialog names the dialog",
              asked.at("error").at("code") == Json("dialogOpen") &&
                  asked.at("dialogs").at(0).at("message") == Json("Sure?") &&
                  asked.at("execution") != Json("notSent"),
              asked);
        const auto start = std::chrono::steady_clock::now();
        const auto stopped = act("click", "Plain", Json::object{}, 5000);
        const auto took = std::chrono::steady_clock::now() - start;
        check("with it open the next action is refused at once, unsent",
              unsent(stopped) && stopped.at("error").at("code") == Json("dialogOpen") &&
                  took < std::chrono::seconds(1),
              stopped);
        const auto answered =
            agent.call("act", Json{{"action", "dialog"}, {"accept", true}, {"response", "none"}});
        check("the dialog takes its answer", answered.at("ok") == Json(true), answered);
        page.wait_for_function("window.answer===true");
        check("the refused click never reached the page",
              seen().find("click:plain") == std::string::npos);
        // One that opens later, between two actions.
        act("click", "Later", Json::object{}, 5000);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto late = act("fill", "Name", Json{{"value", "Eve"}}, 5000);
        check("a dialog that opened between two actions refuses the second",
              unsent(late) && late.at("error").at("code") == Json("dialogOpen"), late);
        agent.call("act", Json{{"action", "dialog"}, {"accept", false}, {"response", "none"}});
        page.wait_for_function("window.answer===false");
        check("and leaves the field as it was",
              page.evaluate("document.getElementById('name').value") == Json("Ada"));
        done = act("click", "Plain", Json::object{}, 5000);
        check("after the answer the page takes input again", done.at("delivered") == Json(true),
              done);
        // Nothing waits out its time behind a dialog: the click that opens one, the look after
        // the answer that opens the next, a look of its own and a wait all say so as it opens.
        const auto timed = [](const std::function<Json()>& run) {
          const auto from = std::chrono::steady_clock::now();
          auto answer = run();
          answer["ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - from)
                             .count();
          return answer;
        };
        const auto names = [](const Json& answer, const char* error, const char* message) {
          return answer.contains(error) && answer.at(error).at("code") == Json("dialogOpen") &&
                 answer.at("dialogs").at(0).at("message") == Json(message) &&
                 answer.at("ms").as_int() < 4000;
        };
        const auto first = timed([&] { return act("click", "Twice", Json::object{}, 15000); });
        check("a click that opens a dialog answers as it opens", names(first, "error", "Which?"),
              first);
        const auto reply = timed([&] {
          return agent.call("act", Json{{"action", "dialog"},
                                        {"accept", true},
                                        {"promptText", "v5"},
                                        {"timeoutMs", 15000}});
        });
        check("an answer the page follows with another dialog does not wait it out",
              reply.at("ok") == Json(true) && reply.at("ms").as_int() < 4000, reply);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto look = timed([&] { return agent.call("observe", Json{{"timeoutMs", 15000}}); });
        check("a look at a stopped page names the dialog", names(look, "error", "Done v5"), look);
        const auto held =
            timed([&] { return agent.call("wait", Json{{"text", "x"}, {"timeoutMs", 15000}}); });
        check("and so does a wait", names(held, "error", "Done v5"), held);
        agent.call("act", Json{{"action", "dialog"}, {"accept", true}, {"response", "none"}});
        page.wait_for_function("window.answer==='v5'");
        outline = observed();
        check("a grid's cell that takes the focus has a ref and shows its value",
              outline.find("gridcell \"Q4 Cloud\" [ref=") != std::string::npos &&
                  outline.find("text \"$11,000\"") != std::string::npos &&
                  outline.find("gridcell \"Input\"") == std::string::npos,
              Json(outline));
        done = act("doubleclick", "Q4 Cloud", Json::object{}, 5000);
        check(
            "and can be double-clicked",
            done.at("delivered") == Json(true) && page.evaluate("window.answer") == Json("edited"),
            done);
        page.evaluate(
            "document.body.insertAdjacentHTML('beforeend',"
            "'<input id=files type=file multiple required>');1");
        const auto input = page.locator("#files");
        const auto files = [&](const std::vector<std::string>& paths) {
          page.evaluate("seen.length=0;1");
          input.set_input_files(paths);
          return page.evaluate(
              "[[...files.files].map(f=>f.name).join(),files.value==='',files.checkValidity(),"
              "seen.join()]");
        };
        const auto one = (out / "one.txt").string(), two = (out / "two.txt").string();
        std::ofstream(one) << "1";
        std::ofstream(two) << "2";
        const std::string told = "input:files,change:files";
        const Json none(Json::array{"", true, false, told});
        auto chosen = files({one, two});
        check("a file input takes files",
              chosen == Json(Json::array{"one.txt,two.txt", false, true, told}), chosen);
        chosen = files({});
        check("an empty list clears it, and the page is told", chosen == none, chosen);
        chosen = files({});
        check("clearing it again tells the page nothing",
              chosen == Json(Json::array{"", true, false, ""}), chosen);
        chosen = files({one});
        check("it takes a file after that",
              chosen == Json(Json::array{"one.txt", false, true, told}), chosen);
        driver.call("upload", Json{{"selector", "#files"}, {"files", Json::array{}}});
        chosen = page.evaluate("files.files.length");
        check("an agent's upload of no files clears it", chosen == Json(0), chosen);
      }
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"backend", backend}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " agent action checks on " << backend
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
