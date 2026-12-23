// SPDX-License-Identifier: MIT
// Code mode without a browser: the catalogue as TypeScript, and the runner's
// exchange with its script page. This process, run with --engine, stands in
// for the engine and plays the page's side from a script of events, so what
// is tested here is the runner: which tool calls it makes, what it answers,
// and how it ends a run. tests/integration/code_mode_workflows.cpp runs real
// JavaScript in a real browser.
#include "suitecut/agent_tools.hpp"
#include "suitecut/code_mode.hpp"
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using suitecut::Json;
using namespace std::chrono_literals;
namespace {
void check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}
void packet(Json header, const Json& result = {}) {
  const auto payload = header.at("type").as_string() == "ready" ? std::string{} : result.dump();
  header["version"] = 1;
  header["bytes"] = payload.size();
  const auto text = header.dump();
  const auto size = static_cast<std::uint32_t>(text.size());
  const char prefix[4]{static_cast<char>(size), static_cast<char>(size >> 8),
                       static_cast<char>(size >> 16), static_cast<char>(size >> 24)};
  std::cout.write(prefix, 4).write(text.data(), static_cast<std::streamsize>(text.size()));
  std::cout.write(payload.data(), static_cast<std::streamsize>(payload.size())).flush();
}
Json event(const char* kind, Json fields) { return Json{{kind, std::move(fields)}}; }
// What the script page would send for each program the test names in its code.
std::deque<std::string> program(const std::string& bootstrap) {
  const auto done = [](Json fields) { return event("done", std::move(fields)).dump(); };
  if (has(bootstrap, "PROGRAM calls"))
    return {event("call", Json{{"id", 1}, {"tool", "echo"}, {"arguments", Json{{"a", 1}}}}).dump(),
            event("sleep", Json{{"id", 2}, {"ms", 30}}).dump(),
            event("call", Json{{"id", 3}, {"tool", "fail"}, {"arguments", Json::object{}}}).dump(),
            event("call", Json{{"id", 4}, {"tool", "code"}, {"arguments", Json::object{}}}).dump(),
            done(Json{{"ok", true},
                      {"value", Json{{"answer", 42}}},
                      {"logs", Json::array{"first", "warn: second"}}})};
  if (has(bootstrap, "PROGRAM refused"))
    return {
        event("call", Json{{"id", 1}, {"tool", "act"}, {"arguments", Json::object{}}}).dump(),
        event("call", Json{{"id", 2}, {"tool", "wait"}, {"arguments", Json::object{}}}).dump(),
        event("call", Json{{"id", 3}, {"tool", "evaluate"}, {"arguments", Json::object{}}}).dump(),
        done(Json{{"ok", true}, {"logs", Json::array{}}})};
  if (has(bootstrap, "PROGRAM nothing")) return {done(Json{{"ok", true}, {"logs", Json::array{}}})};
  if (has(bootstrap, "PROGRAM throws"))
    return {done(Json{{"ok", false},
                      {"error", "TypeError: bad\n    at code:2:3"},
                      {"logs", Json::array{"before"}}})};
  if (has(bootstrap, "PROGRAM garbage")) return {"{not json"};
  // A page the code navigated away answers every step with this, not with a request.
  if (has(bootstrap, "PROGRAM left")) return {"suitecut:left"};
  if (has(bootstrap, "PROGRAM late"))
    return {event("call", Json{{"id", 1}, {"tool", "slow"}, {"arguments", Json::object{}}}).dump()};
  return {};  // PROGRAM hang: the script never asks for anything.
}
int engine() {
  packet(Json{{"type", "ready"}, {"pageId", 1}, {"cefVersion", "code-test"}, {"timestampMs", 1}});
  std::deque<std::string> events;
  Json::array settled, bootstraps;
  int contexts = 1, pages = 1, closed_pages = 0, closed_contexts = 0;
  std::string line;
  while (std::getline(std::cin, line)) {
    const auto request = Json::parse(line);
    const auto& command = request.at("command").as_string();
    Json result;
    bool answer = true;
    int ready = 0;
    if (command == "context") {
      const auto& action = request.at("action").as_string();
      if (action == "create")
        result = Json{{"contextId", ++contexts}};
      else if (action == "newPage")
        result = Json{{"pageId", ready = ++pages}};
      else if (action == "closePage")
        ++closed_pages;
      else if (action == "close")
        ++closed_contexts;
    } else if (command == "evaluate") {
      const auto& expression = request.at("expression").as_string();
      if (!request.contains("pageId") || request.at("pageId").as_int() == 1) {
        // The test's own page: what the engine saw.
        result = Json{{"result", Json{{"value", Json{{"settled", settled},
                                                     {"bootstraps", bootstraps},
                                                     {"contexts", contexts - 1},
                                                     {"closedPages", closed_pages},
                                                     {"closedContexts", closed_contexts}}}}}};
      } else if (has(expression, "__suitecutRun.next()")) {
        if (events.empty())
          answer = false;  // A script that is still running, or stuck.
        else {
          result = Json{{"result", Json{{"value", events.front()}}}};
          events.pop_front();
        }
      } else if (has(expression, "__suitecutRun.settle(")) {
        // Every step first asks whether the page is still the runner's own.
        if (!expression.starts_with("location.href === 'about:blank' && typeof "
                                    "globalThis.__suitecutRun === 'object' ? ("))
          return 3;
        settled.emplace_back(expression);
        result = Json{{"result", Json{{"value", Json{}}}}};
      } else if (has(expression, "__suitecutRun.logs()")) {
        result = Json{{"result", Json{{"value", "[\"kept\"]"}}}};
      } else {
        bootstraps.emplace_back(has(expression, "new AsyncFunction('browser', 'sleep', 'console'"));
        events = program(expression);
        settled.clear();
        result = Json{{"result", Json{{"value", true}}}};
      }
    }
    if (!answer) continue;
    packet(Json{{"type", "response"}, {"id", request.at("id")}, {"ok", true}, {"error", ""}},
           result);
    if (ready)
      packet(Json{
          {"type", "ready"}, {"pageId", ready}, {"cefVersion", "code-test"}, {"timestampMs", 1}});
  }
  return 0;
}
Json tool(const char* name, Json properties, Json::array required = {}) {
  return Json{{"name", name},
              {"description", std::string("Does ") + name + ". */ stays a comment"},
              {"inputSchema", Json{{"type", "object"},
                                   {"properties", std::move(properties)},
                                   {"required", std::move(required)},
                                   {"additionalProperties", false}}}};
}
void declarations() {
  const Json target{
      {"type", "object"},
      {"properties",
       Json{{"kind", Json{{"type", "string"}, {"enum", Json::array{"ref", "css"}}}},
            {"value", Json{{"type", "string"}}},
            {"framePath", Json{{"type", "array"}, {"items", Json{{"type", "string"}}}}}}},
      {"required", Json::array{"kind", "value"}}};
  const Json catalog = Json::array{
      tool("click", Json{{"target", target}, {"ref", Json{{"type", "string"}}}}),
      tool("drag", Json{{"source", target}, {"target", target}}, {"source", "target"}),
      tool("frames", Json::object{}),
      tool("route",
           Json{{"fields",
                 Json{{"type", "object"},
                      {"properties", Json{{"status", Json{{"type", "integer"}}},
                                          {"offline", Json{{"type", "boolean"}}},
                                          {"headers", Json{{"type", "object"}}},
                                          {"who", Json{{"type", Json::array{"object", "null"}}}},
                                          {"content-type", Json{{"type", "string"}}},
                                          {"free", Json::object{}}}},
                      {"required", Json::array{"status"}}}}},
           {"fields"}),
      suitecut::code_tool(Json::array{})};
  const auto api = suitecut::code_api(catalog);
  const std::string shape = "{ framePath?: string[]; kind: \"ref\" | \"css\"; value: string; }";
  check(has(api, "type Target = " + shape + ";\n"), "A shape tools share is declared once");
  check(api.find(shape) == api.rfind(shape), "and used by name everywhere else");
  check(has(api, "  click(args?: { ref?: string; target?: Target; }): Promise<any>;\n"),
        "Optional arguments make the argument object optional");
  check(has(api, "  drag(args: { source: Target; target: Target; }): Promise<any>;\n"),
        "Required arguments make it required");
  check(has(api, "  frames(): Promise<any>;\n"), "A tool with no arguments takes none");
  check(has(api,
            "fields: { \"content-type\"?: string; free?: any; headers?: Record<string, any>; "
            "offline?: boolean; status: number; who?: Record<string, any> | null; }"),
        "Nested objects, unions, quoted keys and untyped values are declared");
  check(has(api, "/** Does click. * / stays a comment */"), "A description cannot end its comment");
  check(!has(api, "  code("), "The code tool is not offered to its own script");
  check(has(api, "declare function sleep(ms: number): Promise<void>;") &&
            has(api, "declare const console:"),
        "sleep and console are declared");
  // The real catalogues: every tool is a method, and the code tool carries them.
  for (const char* groups : {"core", "all"}) {
    const auto real = suitecut::agent_tool_catalog(groups);
    const auto text = suitecut::code_api(real);
    for (const auto& one : real.as_array())
      check(has(text, "  " + one.at("name").as_string() + "("), "A catalogue tool has no method");
    const auto published = suitecut::code_tool(real);
    check(published.at("name") == Json("code") &&
              has(published.at("description").as_string(), text) &&
              published.at("inputSchema").at("required") == Json(Json::array{"code"}),
          "The code tool describes the API it runs against");
  }
  bool refused = false;
  try {
    suitecut::code_api(Json::object{});
  } catch (const std::invalid_argument&) {
    refused = true;
  }
  check(refused, "A catalogue is an array");
}
}  // namespace
int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]) == "--engine") return engine();
  try {
    declarations();
    suitecut::LaunchOptions options;
    options.executable = std::filesystem::canonical(argv[0]).string();
    options.arguments = {"--engine"};
    auto browser = suitecut::Browser::launch(options);
    auto page = browser.main_page();
    const auto seen = [&] { return page.evaluate("seen"); };
    {
      suitecut::CodeRunner runner(browser);
      Json::array called;
      const suitecut::CodeRunner::Call call = [&](const std::string& name, const Json& arguments) {
        called.emplace_back(Json{{"tool", name}, {"arguments", arguments}});
        if (name == "fail") throw std::runtime_error("the tool said \"no\"");
        if (name == "slow") std::this_thread::sleep_for(200ms);
        return Json{{"echo", arguments}, {"__proto__", "kept"}};
      };
      for (const auto& bad : Json::array{
               Json(Json::object{}), Json{{"code", 1}}, Json{{"code", "x"}, {"extra", 1}},
               Json{{"code", "x"}, {"timeoutMs", 0}}, Json{{"code", "x"}, {"timeoutMs", "1"}}}) {
        bool invalid = false;
        try {
          runner.run(bad, call);
        } catch (const std::invalid_argument&) {
          invalid = true;
        }
        check(invalid, "Invalid code arguments are refused");
      }
      check(seen().at("contexts") == Json(0), "Refused arguments open no script page");
      const auto before = std::chrono::steady_clock::now();
      const auto ran = runner.run(Json{{"code", "PROGRAM calls"}}, call);
      check(std::chrono::steady_clock::now() - before >= 30ms, "sleep waits here, not in the page");
      check(ran.at("ok") == Json(true) && ran.at("result") == Json{{"answer", 42}} &&
                ran.at("logs") == Json(Json::array{"first", "warn: second"}) &&
                ran.at("calls") == Json(3) && ran.at("durationMs").as_int() >= 30 &&
                !ran.contains("error"),
            "A finished run returns its value, logs and call count");
      check(called == Json::array{Json{{"tool", "echo"}, {"arguments", Json{{"a", 1}}}},
                                  Json{{"tool", "fail"}, {"arguments", Json::object{}}}},
            "Each call reaches its tool once and in order; code is never called");
      auto after = seen();
      const auto& settled = after.at("settled").as_array();
      const auto answer = Json(Json{{"echo", Json{{"a", 1}}}, {"__proto__", "kept"}}.dump()).dump();
      check(settled.size() == 4 && has(settled[0].as_string(), "settle(1,true," + answer + ")") &&
                has(settled[1].as_string(), "settle(2,true)") &&
                has(settled[2].as_string(), "settle(3,false,\"the tool said \\\"no\\\"\")") &&
                has(settled[3].as_string(), "settle(4,false,\"Code cannot start another run"),
            "Results go back as JSON text, failures as their message");
      const Json unsent{{"ok", false},
                        {"execution", "notSent"},
                        {"error", Json{{"code", "staleRef"}, {"message", "Gone"}, {"index", 1}}}};
      const Json unmet{{"ok", false}, {"error", Json{{"code", "unmet"}, {"message", "No"}}}};
      const Json data{{"ok", false}, {"status", 404}};
      runner.run(Json{{"code", "PROGRAM refused"}}, [&](const std::string& name, const Json&) {
        return name == "act" ? unsent : name == "wait" ? unmet : data;
      });
      const auto answers = seen().at("settled").as_array();
      check(answers.size() == 3 &&
                has(answers[0].as_string(),
                    "settle(1,false,\"act failed at actions[1]: staleRef: Gone (execution: "
                    "notSent)\"," +
                        Json(unsent.dump()).dump() + ")") &&
                has(answers[1].as_string(), "settle(2,false,\"wait failed: unmet: No\","),
            "An act or wait that answers ok:false throws in the script, with its whole answer");
      check(has(answers[2].as_string(), "settle(3,true," + Json(data.dump()).dump() + ")"),
            "A page's own ok:false, from evaluate, is a value like any other");
      check(after.at("bootstraps") == Json(Json::array{true}) && after.at("contexts") == Json(1),
            "The code is built as an async function in one script page");
      const auto empty = runner.run(Json{{"code", "PROGRAM nothing"}}, call);
      check(empty.at("ok") == Json(true) && empty.at("result").is_null() &&
                empty.at("calls") == Json(0),
            "A script that returns nothing gives null");
      const auto thrown = runner.run(Json{{"code", "PROGRAM throws"}}, call);
      check(thrown.at("ok") == Json(false) &&
                thrown.at("error") == Json("TypeError: bad\n    at code:2:3") &&
                thrown.at("logs") == Json(Json::array{"before"}) && !thrown.contains("result") &&
                !thrown.contains("timedOut"),
            "A script that throws is a failed run with its logs, not an exception");
      check(seen().at("contexts") == Json(1) && seen().at("closedPages") == Json(0),
            "Runs share the script page");
      const auto stuck = runner.run(Json{{"code", "PROGRAM hang"}, {"timeoutMs", 150}}, call);
      check(stuck.at("ok") == Json(false) && stuck.at("timedOut") == Json(true) &&
                has(stuck.at("error").as_string(), "150 ms") &&
                stuck.at("logs") == Json(Json::array{"kept"}),
            "A run past its deadline is stopped and keeps the logs the page still gives");
      check(seen().at("closedPages") == Json(1) && seen().at("closedContexts") == Json(1),
            "Stopping it closes the script page and its context");
      called.clear();
      const auto late = runner.run(Json{{"code", "PROGRAM late"}, {"timeoutMs", 100}}, call);
      check(late.at("timedOut") == Json(true) && late.at("calls") == Json(1) && called.size() == 1,
            "A tool call that outlasts the deadline is counted, and the run ends after it");
      check(seen().at("contexts") == Json(2) && seen().at("closedContexts") == Json(2),
            "The next run opened a new script page");
      std::string refused;
      try {
        runner.run(Json{{"code", "PROGRAM garbage"}}, call);
      } catch (const std::runtime_error& error) {
        refused = error.what();
      }
      check(has(refused, "not valid JSON") && seen().at("closedContexts") == Json(3),
            "Text that is not JSON ends the run and its page");
      check(runner.run(Json{{"code", "PROGRAM nothing"}}, call).at("ok") == Json(true),
            "and the runner works again afterwards");
      const auto closed = seen().at("closedContexts").as_int();
      called.clear();
      const auto gone = runner.run(Json{{"code", "PROGRAM left"}}, call);
      check(gone.at("ok") == Json(false) && !gone.contains("timedOut") &&
                has(gone.at("error").as_string(), "browser.navigate") && called.empty() &&
                seen().at("closedContexts").as_int() == closed + 1,
            "A page that is no longer the runner's own ends the run and is closed");
      bool no_tools = false;
      try {
        runner.run(Json{{"code", "PROGRAM nothing"}}, {});
      } catch (const std::invalid_argument&) {
        no_tools = true;
      }
      check(no_tools, "A run needs a way to call tools");
    }
    check(seen().at("closedContexts") == Json(4) && seen().at("closedPages") == Json(4),
          "A runner whose last run lost its page has nothing left to close");
    browser.close();
    std::cout << "PASS code API declarations and the runner's exchange, deadlines and cleanup\n";
    return 0;
  } catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
  }
}
