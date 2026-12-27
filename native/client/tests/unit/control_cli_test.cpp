// SPDX-License-Identifier: MIT
#include "control_cli.hpp"
#include "suitecut/agent_tools.hpp"
#include "suitecut/agent_driver.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using suitecut::Json;
namespace {
void check(bool value, const char* why) {
  if (!value) throw std::runtime_error(why);
}
template <class F>
void rejects(F work) {
  try {
    work();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error("Expected invalid argument rejection");
}
bool contains(const Json& catalog, const std::string& name) {
  for (const auto& tool : catalog.as_array())
    if (tool.at("name") == Json(name)) return true;
  return false;
}
}  // namespace
int main() {
  try {
    const auto core = suitecut::agent_tool_catalog();
    check(contains(core, "observe") && contains(core, "act") && contains(core, "profiles") &&
              !contains(core, "evaluate") && !contains(core, "network"),
          "Core is not a small explicit capability catalog");
    check(contains(suitecut::agent_tool_catalog("network,state"), "network") &&
              contains(suitecut::agent_tool_catalog("network,state"), "storage"),
          "Combined capability groups lost tools");
    // Downloads come alone, or with the network group.
    const auto downloads = suitecut::agent_tool_catalog("downloads");
    check(contains(downloads, "download") && !contains(downloads, "network") &&
              !contains(downloads, "webmcp") && !contains(core, "download") &&
              contains(suitecut::agent_tool_catalog("network"), "download"),
          "Downloads are not a group of their own within network");
    // Raw protocol access is a group of its own: `devtools`, and `submit`, `result` and `cancel`,
    // which forward any engine command family. No other group carries any of them;
    // core,debug,media,downloads is what a session has unless its host adds groups.
    const std::vector<std::string> raw{"devtools", "submit", "result", "cancel"};
    check(contains(suitecut::agent_tool_catalog("debug"), "evaluate"),
          "The debug group lost evaluate");
    for (const auto* groups :
         {"debug", "core,debug", "core,debug,media,downloads", "network,state,debug,media"}) {
      const auto without = suitecut::agent_tool_catalog(groups);
      for (const auto& name : raw)
        check(!contains(without, name), "Raw protocol access is reachable without its own group");
    }
    const auto with_raw = suitecut::agent_tool_catalog("core,devtools");
    for (const auto& name : raw)
      check(contains(with_raw, name), "The devtools group lost a raw protocol tool");
    check(with_raw.as_array().size() == core.as_array().size() + raw.size() &&
              suitecut::agent_tool_catalog("devtools") == with_raw,
          "The devtools group is not exactly the raw protocol tools on top of core");
    bool listed = false;
    const auto profiles = suitecut::agent_tool_profiles();
    for (const auto& profile : profiles.as_array())
      listed = listed || profile.at("name") == Json("devtools");
    check(listed, "The devtools group is not listed among the groups");
    const auto all = suitecut::agent_tool_catalog("all");
    const auto driver = suitecut::AgentDriver::tools();
    for (const auto& tool : driver.as_array())
      check(contains(all, tool.at("name").as_string()), "Full driver capability lost");
    rejects([] { suitecut::agent_tool_catalog("core,typo"); });
    rejects([] { suitecut::agent_tool_catalog("core,"); });
    const Json compact{{"format", "compact"}};
    auto request = suitecut::control::cli_request({"fill", "@e2", "literal $() `text`\nUTF8 ✓"},
                                                  compact, "none");
    check(request.at("arguments").at("value") == Json("literal $() `text`\nUTF8 ✓") &&
              request.at("arguments").at("ref") == Json("e2") &&
              request.at("arguments").at("response") == Json("none"),
          "CLI changes text or response semantics");
    request = suitecut::control::cli_request({"dblclick", "10.5", "20"}, compact);
    check(request.at("arguments").at("event") == Json("doubleclick") &&
              request.at("arguments").at("x").as_double() == 10.5,
          "Coordinate double-click lost");
    request = suitecut::control::cli_request({"drag", "10", "20", "30", "40"}, compact);
    check(request.at("arguments").at("steps") == Json(20) &&
              request.at("arguments").at("to").at("x") == Json(30.0),
          "Coordinate drag lacks interpolation default");
    request = suitecut::control::cli_request({"wait", "e3", "enabled"}, compact);
    check(request.at("tool") == Json("wait") &&
              request.at("arguments").at("state") == Json("enabled"),
          "Wait condition parsed incorrectly");
    check(suitecut::control::cli_request({"read"}, compact).at("arguments") == Json(Json::object{}),
          "read alone is the page's text");
    request =
        suitecut::control::cli_request({"read", "list", "@e3", "scroll", "find", "Ada"}, compact);
    check(request.at("tool") == Json("read") &&
              request.at("arguments") ==
                  Json{{"as", "list"}, {"ref", "e3"}, {"scroll", true}, {"find", "Ada"}},
          "read takes a list, where it is, and what to look for");
    rejects([&] { suitecut::control::cli_request({"read", "rows"}, compact); });
    rejects([&] { suitecut::control::cli_request({"read", "table", "find"}, compact); });
    request = suitecut::control::cli_request({"code", "return await browser.read()"}, compact);
    check(request.at("tool") == Json("code") &&
              request.at("arguments") == Json{{"code", "return await browser.read()"}},
          "code passes its script as it is, without observation options");
    rejects([&] { suitecut::control::cli_request({"code"}, compact); });
    rejects([&] { suitecut::control::cli_request({"code", "a", "b"}, compact); });
    const auto few = suitecut::agent_tool_catalog("core");
    const auto unknown = suitecut::control::not_selected("open", few);
    check(unknown.starts_with("There is no tool named open. The tools here are ") &&
              unknown.find("observe") != std::string::npos,
          "A script's call to a tool that does not exist names it and the tools there are");
    check(suitecut::control::not_selected("snapshot", few)
                  .starts_with(
                      "The tool snapshot is outside the selected capability groups; --tools ") &&
              suitecut::control::not_selected("recording", few).find("--tools media selects") !=
                  std::string::npos,
          "A tool of another group is told apart from one that does not exist");
    check(suitecut::control::cli_help().find("code SCRIPT") != std::string::npos &&
              suitecut::control::cli_help().find("api [GROUP]") != std::string::npos,
          "Help names the code command and the API listing");
    request = suitecut::control::cli_request({"find", "Checkout"}, compact);
    check(request.at("arguments").at("query") == Json("Checkout"), "Snapshot search lost");
    request = suitecut::control::cli_request({"tabs", "switch", "2"}, compact);
    check(request.at("tool") == Json("pages") && request.at("arguments").at("pageId") == Json(2),
          "Tab command parsed incorrectly");
    rejects([&] { suitecut::control::cli_request({"click", "e2", "junk"}, compact); });
    rejects([&] { suitecut::control::cli_request({"drag", "1", "2", "3"}, compact); });
    // Anything but eN names a control. The shell takes the quotes out of a name typed as words.
    const auto named = [&](const std::vector<std::string>& words) {
      return suitecut::control::cli_request(words, compact).at("arguments").at("ref").as_string();
    };
    check(named({"click", "button \"Save\""}) == "button \"Save\"" &&
              named({"click", "button", "Save as draft"}) == "button \"Save as draft\"" &&
              named({"click", "button", "Open", "in", "row", "EX-2"}) ==
                  "button \"Open\" in row \"EX-2\"" &&
              named({"click", "Open", "in", "e12"}) == "\"Open\" in e12" &&
              named({"fill", "textbox", "Email", "ada"}) == "textbox \"Email\"" &&
              named({"fill", "Email", "ada"}) == "Email" &&
              named({"select", "combobox", "Size", "Large"}) == "combobox \"Size\"" &&
              named({"select", "e4", "Large", "Small"}) == "e4" &&
              named({"select", "combobox", "Size", "in", "row", "EX-2", "L"}) ==
                  "combobox \"Size\" in row \"EX-2\"" &&
              named({"read", "table", "table", "Orders", "find", "Ada"}) == "table \"Orders\"" &&
              named({"wait", "button", "Save", "enabled"}) == "button \"Save\"",
          "A control named in words lost its role, name or place");
    rejects([&] { suitecut::control::cli_request({"click", "button \"Open"}, compact); });
    rejects([&] { suitecut::control::cli_request({"click"}, compact); });
    rejects([&] { suitecut::control::cli_request({"batch", "{}"}, compact); });
    // A batch's steps are written as commands or as act's fields.
    request = suitecut::control::cli_request(
        {"batch", R"([["fill","e5","Ada"],["press","Tab"],["wait","text","Saved"],)"
                  R"(["snapshot","--interactive","--scope","main"],["find","Total","--urls"],)"
                  R"(["scroll",300],{"action":"click","ref":"e7"}])"},
        compact);
    check(request.at("tool") == Json("act") &&
              request.at("arguments").at("actions") ==
                  Json(Json::array{
                      Json{{"action", "fill"}, {"ref", "e5"}, {"value", "Ada"}},
                      Json{{"action", "press"}, {"key", "Tab"}},
                      Json{{"action", "wait"}, {"text", "Saved"}},
                      Json{{"action", "snapshot"}, {"interactive", true}, {"scope", "main"}},
                      Json{{"action", "snapshot"}, {"query", "Total"}, {"urls", true}},
                      Json{{"action", "mouse"},
                           {"event", "wheel"},
                           {"deltaY", 300.0},
                           {"deltaX", 0.0}},
                      Json{{"action", "click"}, {"ref", "e7"}}}),
          "Batch steps written as commands become their actions");
    request = suitecut::control::cli_request(
        {"batch", R"([["get","value","e5"],["read","table","find","Ada"],["tabs","switch",2],)"
                  R"(["tabs"],["snapshot","--outline"]])"},
        compact);
    check(request.at("arguments").at("actions") ==
              Json(Json::array{
                  Json{{"action", "get"}, {"kind", "value"}, {"ref", "e5"}},
                  Json{{"action", "read"}, {"as", "table"}, {"find", "Ada"}},
                  Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", 2}},
                  Json{{"action", "tabs"}, {"do", "list"}},
                  Json{{"action", "snapshot"}, {"format", "outline"}, {"delta", false}}}),
          "Batch steps that read a value, a table or the tabs");
    {
      using suitecut::control::brief_reply;
      using suitecut::control::changes_by_default;
      // What went as asked is not said; what did not, and what the page did, is.
      const Json done{{"ok", true},
                      {"action", "click"},
                      {"delivered", true},
                      {"effect", "unverified"},
                      {"execution", "completed"},
                      {"completion", "unverified"},
                      {"result", Json{}},
                      {"status", "succeeded"}};
      auto told = done;
      told["requests"] = Json::array{"POST /save 200"};
      const Json observation{
          {"ok", true},         {"format", "changes"}, {"outline", "+ - text \"a\""},
          {"url", "http://x/"}, {"title", "X"},        {"unchanged", 12},
          {"added", 1},         {"removed", 0},        {"revision", 4},
          {"controlCount", 9},  {"truncated", false},  {"untrustedWebsiteData", true}};
      auto reply = done;
      reply.as_object().erase("action");
      reply.as_object().erase("status");
      reply["results"] = Json::array{done, told, done};
      reply["observation"] = observation;
      auto brief = brief_reply(reply, "snapshot --full");
      check(
          brief == Json{{"ok", true},
                        {"steps", 3},
                        {"results", Json::array{Json{{"action", "click"},
                                                     {"index", 1},
                                                     {"requests", Json::array{"POST /save 200"}}}}},
                        {"observation",
                         Json{{"outline", "+ - text \"a\""},
                              {"url", "http://x/"},
                              {"title", "X"},
                              {"untrustedWebsiteData", true},
                              {"notShown",
                               "12 lines are as you last read them; snapshot --full shows the "
                               "whole page"}}}},
          "A brief reply keeps what says nothing or loses what does");
      auto opened = done;
      opened["action"] = "navigate";
      opened["result"] = Json{{"status", 404}, {"headers", Json{{"Server", "x"}}}};
      const auto missing = brief_reply(opened, "W");
      opened["result"]["status"] = 200;
      check(missing.at("httpStatus") == Json(404) && !missing.contains("result") &&
                brief_reply(opened, "W") == Json{{"ok", true}, {"action", "navigate"}},
            "Opening a page answers with its headers, or hides that it failed");
      auto unchanged = observation;
      unchanged["outline"] = "";
      check(brief_reply(unchanged, "W").at("notShown").as_string().starts_with("nothing changed; "),
            "A page that did not change is not said to be the same");
      // A failure keeps every field about what was sent, and its one description.
      const Json failed{{"ok", false},
                        {"delivered", false},
                        {"execution", "partial"},
                        {"effect", "unverified"},
                        {"completion", "unverified"},
                        {"error", Json{{"code", "covered"},
                                       {"message", "Covered"},
                                       {"cause", "Covered\n at f (x:1)"},
                                       {"recovery", "Close it"},
                                       {"index", 1}}},
                        {"results", Json::array{done,
                                                Json{{"ok", false},
                                                     {"status", "failed"},
                                                     {"action", "click"},
                                                     {"delivered", Json{}},
                                                     {"execution", "outcomeUnknown"},
                                                     {"error", Json{{"code", "covered"}}}},
                                                Json{{"ok", false},
                                                     {"status", "skipped"},
                                                     {"delivered", false},
                                                     {"execution", "notSent"}}}}};
      brief = brief_reply(failed, "W");
      check(brief == Json{{"ok", false},
                          {"delivered", false},
                          {"execution", "partial"},
                          {"steps", 3},
                          {"done", 1},
                          {"error", Json{{"code", "covered"},
                                         {"message", "Covered"},
                                         {"recovery", "Close it"},
                                         {"index", 1}}}},
            "A brief failure lost what was sent or said it twice");
      auto uncertain = done;
      uncertain["ok"] = false;
      uncertain["delivered"] = Json{};
      uncertain["execution"] = "outcomeUnknown";
      check(brief_reply(uncertain, "W").contains("delivered") &&
                brief_reply(uncertain, "W").at("execution") == Json("outcomeUnknown"),
            "A brief reply hides an uncertain delivery");
      // Reading a page again gives its changes; looking something up, or asking for it whole or as
      // JSON, does not.
      check(changes_by_default("observe", Json::object{}).at("delta") == Json(true) &&
                changes_by_default("observe", Json{{"scope", "main"}}).at("delta") == Json(true) &&
                changes_by_default("observe", Json{{"delta", false}}).at("delta") == Json(false) &&
                !changes_by_default("observe", Json{{"query", "x"}}).contains("delta") &&
                !changes_by_default("observe", Json{{"format", "full"}}).contains("delta") &&
                !changes_by_default("observe", Json{{"mode", "frames"}}).contains("delta"),
            "The wrong readings default to changes");
      const Json steps{{"actions", Json::array{Json{{"action", "snapshot"}},
                                               Json{{"action", "click"}, {"ref", "e1"}}}}};
      check(changes_by_default("act", steps).at("actions").at(0).at("delta") == Json(true) &&
                !changes_by_default("act", steps).at("actions").at(1).contains("delta"),
            "A sequence's snapshot does not default to changes");
      auto whole = steps;
      whole["response"] = "full";
      check(changes_by_default("act", whole) == whole, "A full sequence was given changes");
    }
    for (const char* steps : {R"([["screenshot"]])", R"([["batch","[]"]])",
                              R"([["snapshot","--scope"]])", R"([[]])", R"([["fill","e5"]])"})
      rejects([&] { suitecut::control::cli_request({"batch", steps}, compact); });
    rejects([&] { suitecut::control::cli_request({"call", "evaluate", "[]"}, compact); });
    std::cout << "PASS native CLI parsing, literal input, capability discovery and full-surface "
                 "preservation\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
