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
    // Raw protocol access is a group of its own: `devtools`, and `submit`, `result` and `cancel`,
    // which forward any engine command family. No other group carries any of them;
    // core,debug,media is what a session has unless its host adds groups.
    const std::vector<std::string> raw{"devtools", "submit", "result", "cancel"};
    check(contains(suitecut::agent_tool_catalog("debug"), "evaluate"),
          "The debug group lost evaluate");
    for (const auto* groups :
         {"debug", "core,debug", "core,debug,media", "network,state,debug,media"}) {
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
    rejects([&] { suitecut::control::cli_request({"click", "../bad"}, compact); });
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
    for (const char* steps : {R"([["read"]])", R"([["screenshot"]])", R"([["batch","[]"]])",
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
