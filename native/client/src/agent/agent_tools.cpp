// SPDX-License-Identifier: MIT
#include "suitecut/agent_tools.hpp"
#include "suitecut/agent_driver.hpp"
#include "suitecut/simple_agent.hpp"
#include <map>
#include <set>
#include <stdexcept>

namespace suitecut {
namespace {
const std::map<std::string, std::string> groups{
    {"navigate", "core"},      {"snapshot", "core"},
    {"click", "core"},         {"double_click", "core"},
    {"hover", "core"},         {"focus", "core"},
    {"clear", "core"},         {"check", "core"},
    {"uncheck", "core"},       {"scroll_into_view", "core"},
    {"fill", "core"},          {"type", "core"},
    {"select", "core"},        {"press", "core"},
    {"insert_text", "core"},   {"keyboard", "core"},
    {"mouse", "core"},         {"drag", "core"},
    {"read", "core"},          {"upload", "core"},
    {"wait_for", "core"},      {"history", "core"},
    {"frames", "core"},        {"frame_snapshot", "core"},
    {"viewport", "core"},      {"get", "core"},
    {"batch", "core"},         {"pages", "core"},
    {"diff", "core"},          {"dialog", "core"},
    {"screenshot", "core"},    {"network", "network"},
    {"download", "downloads"}, {"webmcp", "network"},
    {"state", "state"},        {"storage", "state"},
    {"credentials", "state"},  {"evaluate", "debug"},
    {"devtools", "devtools"},  {"console", "debug"},
    {"initScript", "debug"},   {"submit", "devtools"},
    {"result", "devtools"},    {"cancel", "devtools"},
    {"events", "debug"},       {"emulation", "debug"},
    {"tracing", "debug"},      {"profiler", "debug"},
    {"recording", "media"},    {"pdf", "media"},
    {"image_compare", "media"}};
}
Json agent_tool_profiles() {
  return Json::array{
      Json{{"name", "core"},
           {"description", "Compact UI observations, actions, waits, navigation, frames and tabs"}},
      Json{{"name", "network"},
           {"description", "Network routing, downloads and page-published WebMCP tools"}},
      // Within `network` too. On its own it needs none of what that group has the engine
      // keep, such as response bodies.
      Json{{"name", "downloads"}, {"description", "What a tab downloads: list, save, cancel"}},
      Json{{"name", "state"},
           {"description", "Cookies, origin storage, saved state and credential vault"}},
      Json{{"name", "debug"},
           {"description",
            "Evaluation, console, init scripts, the event queue, emulation, traces and "
            "profiling"}},
      // On its own, and in no default: tools that can do what every other group gates (read
      // any cookie or response body, intercept requests) and can switch off the tracking the
      // engine's own waits depend on. `devtools` sends a DevTools protocol command; `submit`
      // sends an engine command of any family, raw DevTools among them, and `result` and
      // `cancel` follow it up.
      Json{{"name", "devtools"},
           {"description",
            "Raw DevTools protocol commands and raw engine commands (submit, result, cancel): "
            "everything Chromium's inspector can do, including what the network and state "
            "groups gate and files outside the files root. For agents that debug a site, in a "
            "session whose host trusts them with it"}},
      Json{{"name", "media"}, {"description", "PDF, recording and image comparison"}},
      Json{{"name", "all"},
           {"description", "Complete native driver plus the compact agent interface"}}};
}
Json agent_tool_catalog(const std::string& profiles) {
  std::set<std::string> selected{"core"};
  if (profiles.empty()) throw std::invalid_argument("Invalid tool profile list");
  for (std::size_t begin = 0; begin < profiles.size();) {
    const auto end = profiles.find(',', begin);
    const auto name = profiles.substr(begin, end == std::string::npos ? end : end - begin);
    if (name != "core" && name != "network" && name != "downloads" && name != "state" &&
        name != "debug" && name != "devtools" && name != "media" && name != "all")
      throw std::invalid_argument("Unknown tool profile: " + name);
    selected.insert(name);
    if (end == std::string::npos) break;
    begin = end + 1;
    if (begin == profiles.size()) throw std::invalid_argument("Empty tool profile");
  }
  if (selected.contains("network")) selected.insert("downloads");
  static const auto simple_tools = SimpleAgent::tools();
  auto result = simple_tools;
  result.as_array().push_back(Json{
      {"name", "profiles"},
      {"description", "List native tool capability groups; this does not launch a browser"},
      {"inputSchema",
       Json{{"type", "object"}, {"properties", Json::object{}}, {"additionalProperties", false}}}});
  // Keep the common catalog small. Explicit primitive tools remain available
  // through all; core uses act rather than advertising every input spelling.
  const std::set<std::string> core{"navigate", "read", "pages",  "frames",
                                   "viewport", "get",  "upload", "history"};
  static const auto driver_tools = AgentDriver::tools();
  for (const auto& tool : driver_tools.as_array()) {
    const auto& name = tool.at("name").as_string();
    const auto found = groups.find(name);
    if (selected.contains("all") ||
        (found != groups.end() && ((found->second == "core" && core.contains(name)) ||
                                   (found->second != "core" && selected.contains(found->second)))))
      result.as_array().push_back(tool);
  }
  return result;
}
}  // namespace suitecut
