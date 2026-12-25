// SPDX-License-Identifier: MIT
#include "control_cli.hpp"
#include "suitecut/agent.hpp"
#include "suitecut/agent_tools.hpp"
#include "suitecut/observation.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <openssl/evp.h>
#include <stdexcept>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace suitecut::control {
namespace {
void need(bool value, const char* why) {
  if (!value) throw std::invalid_argument(why);
}
double number(const std::string& input) {
  const auto value = Json::parse(input);
  need(value.is_number() && std::isfinite(value.as_double()), "Expected a finite numeric argument");
  return value.as_double();
}
Json integer(const std::string& input) {
  auto value = Json::parse(input);
  need(value.is_integer(), "Expected an integer argument");
  return value;
}
std::string ref(std::string value) {
  if (value.starts_with('@')) value.erase(0, 1);
  // Anything but eN is a control's name.
  if (!(value.size() > 1 && value[0] == 'e' &&
        value.find_first_not_of("0123456789", 1) == std::string::npos))
    suitecut::check_control_name(value);
  return value;
}
// The control words[from..to) say. A shell takes the quotes out of  click button "Save as draft",
// which leaves a role and a name as two words.
std::string control(const std::vector<std::string>& words, std::size_t from, std::size_t to) {
  need(from < to, "Name a control: its ref (e12), or its role and name (button \"Save\")");
  if (to - from == 1) return ref(words[from]);
  std::string out;
  bool role = true;  // Where a role can stand: first, and after "in".
  for (auto at = from; at < to; ++at) {
    const auto& word = words[at];
    if (!out.empty()) out += ' ';
    const bool plain = (role && suitecut::outline_role(word)) || (at > from && word == "in") ||
                       (role && at > from && word[0] == 'e' && word.size() > 1 &&
                        word.find_first_not_of("0123456789", 1) == std::string::npos) ||
                       word.find('"') != std::string::npos;
    out += plain ? word : Json(word).dump();
    role = at > from && word == "in";
  }
  return ref(std::move(out));
}
bool numeric(const std::string& word) {
  return !word.empty() && word.find_first_not_of("0123456789.-") == std::string::npos;
}
// A batch step written as a command, ["fill","e5","text"], becomes the action it stands for.
Json batch_step(const Json& step) {
  if (!step.is_array()) return step;
  std::vector<std::string> words;
  for (const auto& word : step.as_array())
    words.push_back(word.is_string() ? word.as_string() : word.dump());
  need(!words.empty(), "A batch step names a command, such as [\"click\",\"e5\"]");
  Json options = Json::object{};
  if (words[0] == "snapshot" || words[0] == "find")
    for (std::size_t at = 1; at < words.size();) {
      const auto from = at;
      if (!observation_option(words, at, options)) {
        ++at;
        continue;
      }
      words.erase(words.begin() + static_cast<std::ptrdiff_t>(from),
                  words.begin() + static_cast<std::ptrdiff_t>(at + 1));
      at = from;
    }
  const auto request = cli_request(words, options, "none");
  const auto& tool = request.at("tool").as_string();
  auto out = request.at("arguments");
  out.as_object().erase("response");
  if (tool == "get" || tool == "read") {
    out["action"] = tool;
    return out;
  }
  if (tool == "pages") {
    out["do"] = out.at("action");
    out["action"] = "tabs";
    return out;
  }
  if (tool == "act") {
    need(!out.contains("actions"), "A batch cannot hold another batch");
    return out;
  }
  need(tool == "wait" || (tool == "observe" && !out.contains("mode")),
       "A batch step is an action, a wait, a snapshot, a find, get, read or tabs; run other "
       "commands on their own");
  out["action"] = tool == "wait" ? "wait" : "snapshot";
  return out;
}
}  // namespace
bool observation_option(const std::vector<std::string>& words, std::size_t& at, Json& options) {
  const auto& word = words[at];
  const auto value = [&]() -> const std::string& {
    if (at + 1 >= words.size()) throw std::invalid_argument("Missing value for " + words[at]);
    return words[++at];
  };
  if (word == "--full" || word == "--outline") {
    // Asked for by name, the outline is the whole of it.
    options["format"] = "outline";
    if (!options.contains("delta")) options["delta"] = false;
  } else if (word == "--detail" || word == "--compact") {
    options["format"] = word == "--detail" ? "full" : "compact";
  } else if (word == "--interactive" || word == "--urls" || word == "--delta" || word == "--boxes")
    options[word.substr(2)] = true;
  else if (word == "--scope" || word == "--frame")
    options[word.substr(2)] = value();
  else if (word == "--find")
    options["query"] = value();
  else if (word == "--depth")
    options["depth"] = Json::parse(value());
  else
    return false;
  return true;
}
namespace {
bool is(const Json& value, const char* key, const Json& expected) {
  return value.contains(key) && value.at(key) == expected;
}
// Takes out of one action's, wait's or observation's result what says nothing: that it went as
// asked, and counters only a program compares.
void shorten(Json& result) {
  if (!result.is_object()) return;
  auto& fields = result.as_object();
  // Always this: only the page can show that a task is done.
  if (is(result, "completion", "unverified")) fields.erase("completion");
  if (is(result, "effect", "unverified")) fields.erase("effect");
  if (is(result, "ok", true)) {
    if (is(result, "delivered", true)) fields.erase("delivered");
    if (is(result, "execution", "completed")) fields.erase("execution");
    if (is(result, "effect", "confirmed")) fields.erase("effect");
  }
  if (is(result, "status", "succeeded")) fields.erase("status");
  if (result.contains("result") && result.at("result").is_null()) fields.erase("result");
  // A page that was opened answers with every header; only a status that is not success says more
  // than the page itself.
  if (is(result, "action", "navigate") && result.contains("result") &&
      result.at("result").is_object() && result.at("result").contains("status")) {
    const auto answer = result.at("result").at("status");
    fields.erase("result");
    if (answer.is_integer() && answer.as_int() >= 400) result["httpStatus"] = answer;
  }
  if (result.contains("field") && result.at("field") == Json{{"kept", true}}) fields.erase("field");
  // The message is its first line; the rest is the engine's own call stack.
  if (result.contains("error") && result.at("error").is_object() &&
      result.at("error").contains("message"))
    result["error"].as_object().erase("cause");
  for (const auto* key : {"revision", "controlCount", "added", "removed"})
    if (result.contains("outline")) fields.erase(key);
  if (result.contains("outline")) {
    if (is(result, "truncated", false)) fields.erase("truncated");
    if (is(result, "format", "outline")) fields.erase("format");
    if (is(result, "ok", true)) fields.erase("ok");
  }
  if (result.contains("observation")) shorten(result["observation"]);
}
}  // namespace
Json brief_reply(Json result, const std::string& whole) {
  if (!result.is_object()) return result;
  const auto note = [&](Json& holder) {
    if (!holder.is_object() || !is(holder, "format", "changes") || !holder.contains("unchanged"))
      return;
    const auto left = holder.at("unchanged").as_int();
    const bool same = holder.contains("outline") && holder.at("outline") == Json("");
    holder["notShown"] = (same ? "nothing changed; " : "") + std::to_string(left) +
                         (left == 1 ? " line is" : " lines are") + " as you last read them; " +
                         whole + " shows the whole page";
    holder.as_object().erase("unchanged");
    holder.as_object().erase("format");
  };
  note(result);
  if (result.contains("observation")) note(result["observation"]);
  if (result.contains("results") && result.at("results").is_array()) {
    // A sequence: how many steps it had, how many went through, and those with something to say.
    const auto& steps = result.at("results").as_array();
    Json::array telling;
    std::size_t done = 0;
    const auto failed = result.contains("error") && result.at("error").is_object() &&
                                result.at("error").contains("index")
                            ? result.at("error").at("index").as_int()
                            : -1;
    for (std::size_t at = 0; at < steps.size(); ++at) {
      auto step = steps[at];
      if (!step.is_object() || is(step, "status", "skipped")) continue;
      const bool ok = is(step, "ok", true);
      done += ok;
      if (step.contains("observation")) note(step["observation"]);
      shorten(step);
      auto& fields = step.as_object();
      fields.erase("ok");
      if (static_cast<std::int64_t>(at) == failed)
        for (const auto* key : {"error", "status", "delivered", "execution", "effect", "dialogs"})
          fields.erase(key);
      if (fields.empty() || (fields.size() == 1 && step.contains("action"))) continue;
      step["index"] = static_cast<std::int64_t>(at);
      telling.push_back(std::move(step));
    }
    result["steps"] = static_cast<std::int64_t>(steps.size());
    if (done != steps.size()) result["done"] = static_cast<std::int64_t>(done);
    if (telling.empty())
      result.as_object().erase("results");
    else
      result["results"] = std::move(telling);
  }
  shorten(result);
  return result;
}
Json changes_by_default(const std::string& tool, Json arguments) {
  const auto look = [](Json& reading) {
    if (reading.is_object() && !reading.contains("delta") && !reading.contains("query") &&
        !reading.contains("mode") &&
        (!reading.contains("format") || reading.at("format") == Json("outline")))
      reading["delta"] = true;
  };
  if (tool == "observe") look(arguments);
  // A sequence's snapshots take the form of its response unless they say.
  if (tool == "act" && arguments.is_object() && arguments.contains("actions") &&
      arguments.at("actions").is_array() &&
      (!arguments.contains("response") || arguments.at("response") == Json("changes") ||
       arguments.at("response") == Json("outline") || arguments.at("response") == Json("none")))
    for (auto& step : arguments["actions"].as_array())
      if (step.is_object() && step.contains("action") && step.at("action") == Json("snapshot"))
        look(step);
  return arguments;
}
std::string cli_help() {
  return "Native browser control: one C++ engine behind CLI, JSONL and MCP.\n"
         "Start: suitecut-native-control --session NAME --browser /absolute/browser open [URL]\n"
         "Then:  suitecut-native-control --session NAME COMMAND [ARGS]\n"
         "Core commands:\n"
         "  snapshot [--interactive] [--urls] [--scope CSS] [--find TEXT] [--frame ID]\n"
         "           [--full|--compact|--detail] [--boxes]\n"
         "  find TEXT | click REF | click X Y | dblclick REF | dblclick X Y\n"
         "  fill REF TEXT | type REF TEXT | clear REF | hover REF | focus REF\n"
         "  check REF | uncheck REF | select REF VALUE... | press KEY [REF]\n"
         "  scroll DELTA_Y [DELTA_X] | move X Y [STEPS] | down [BUTTON] | up [BUTTON]\n"
         "  drag SOURCE_REF TARGET_REF | drag X1 Y1 X2 Y2 [STEPS]\n"
         "  wait REF STATE | wait text TEXT | wait url URL | wait changed\n"
         "  batch JSON_ARRAY | dialog accept [TEXT] | dialog dismiss\n"
         "  screenshot [--output FILE] | frames | tabs [new|switch|close [ARG]]\n"
         "  viewport WIDTH HEIGHT | get KIND [REF] | status | close\n"
         "  read | read table|list [REF] [scroll] [find TEXT | match TEXT]\n"
         "  code SCRIPT | code -   run JavaScript that calls the tools; - reads standard input\n"
         "REF is a ref from a snapshot (e12) or a control's role and name as a snapshot prints\n"
         "  them, with where it is when several are called that:\n"
         "  click 'button \"Save\"' | fill 'textbox \"Email\"' ada@x.org\n"
         "  click 'button \"Open\" in \"EX-2\"'   in the row, card, dialog or region that says "
         "EX-2,\n"
         "                                    or under that heading\n"
         "  A name is looked up when its step comes, so a batch can go on to pages you have not\n"
         "  read. One that fits several controls clicks nothing and lists them with their refs.\n"
         "Batch: steps in one call, each written as its command:\n"
         "  batch "
         "'[[\"fill\",\"e5\",\"Ada\"],[\"click\",\"button "
         "\\\"Save\\\"\"],[\"wait\",\"text\",\"Saved\"],["
         "\"snapshot\"]]'\n"
         "  or as act's fields, {\"action\":\"fill\",\"ref\":\"e5\",\"value\":\"Ada\"}. It stops "
         "at a failure.\n"
         "Discovery: help GROUP or api [GROUP] (core|network|state|debug|media|devtools|all): the\n"
         "  tools as TypeScript, for code scripts and for call; tools [GROUP]: as JSON schemas;\n"
         "  profiles\n"
         "Advanced: --tools GROUP call TOOL JSON_ARGUMENTS\n"
         "A snapshot is an outline: the page as indented text in reading order, one line per\n"
         "control, heading, landmark and text. A control's line ends in [ref=eN]; pass eN.\n"
         "The first snapshot is the whole page. Later ones are what changed since you last read\n"
         "it (+ new lines, - gone lines, and the unmarked lines they sit inside), with a count\n"
         "of the lines not shown. --full is the whole page; --compact and --detail are JSON,\n"
         "several times longer, --detail with every node and property.\n"
         "--interactive leaves out text, except around controls that read the same;\n"
         "--find keeps matching lines and their containers.\n"
         "Output: one JSON line. --text is for reading: the outline follows as plain text, and\n"
         "the JSON line holds only what is not as asked (no delivered, execution, effect or\n"
         "completion for an action that went through; a batch's results that say something).\n"
         "After an action the reply holds what changed in the outline, in the same way.\n"
         "  --response changes|outline|compact|delta|full|none; --output FILE saves exclusively.\n"
         "Files: every file a command names (an upload, a download, --output) must be in the\n"
         "  session's files root, NAME.files in the session directory; a relative path is taken\n"
         "  there. open --files-root DIR|off sets it when the session starts.\n"
         "Sessions: --idle-ms MS (default 600000), --timeout-ms MS, --session-dir DIR.\n"
         "Recording (--tools media): --ffmpeg FILE, --ffprobe FILE; default beside this program.\n"
         "An idle owned session closes automatically. close retires its browser.\n"
         "A ref names the same element until it leaves the page.\n"
         "Use --response none for a known sequence: no wait for the page and no outline.\n"
         "Input acknowledgement is not proof of a UI effect or task completion.\n"
         "Code: the script is an async function body. await browser.NAME(args) calls a tool of\n"
         "the --tools groups; return a JSON value. Reply: {ok, result, logs, calls}.\n"
         "No positional command: persistent JSONL; --mcp: MCP stdio (core default);\n"
         "--code: code mode, where the one published tool is code.\n";
}
Json cli_request(const std::vector<std::string>& words, Json observation,
                 const std::string& response) {
  need(!words.empty(), "Missing CLI command");
  const auto& command = words[0];
  const auto size = words.size();
  Json args = Json::object{};
  std::string tool = "act";
  auto arity = [&](std::size_t minimum, std::size_t maximum) {
    need(size >= minimum + 1 && size <= maximum + 1, "Incorrect command arguments; see help");
  };
  if (command == "status" || command == "close") {
    arity(0, 0);
    tool = command == "status" ? "_session_status" : "_session_close";
  } else if (command == "code") {
    arity(1, 1);
    tool = "code";
    args = Json{{"code", words[1]}};
  } else if (command == "snapshot" || command == "observe" || command == "find" ||
             command == "screenshot" || command == "frames") {
    tool = "observe";
    args = std::move(observation);
    arity(command == "find" ? 1 : 0, command == "find" ? 1 : 0);
    if (command == "find") args["query"] = words[1];
    if (command == "screenshot") args = Json{{"mode", "screenshot"}};
    if (command == "frames") args = Json{{"mode", "frames"}};
  } else if (command == "open" || command == "navigate") {
    arity(command == "open" ? 0 : 1, 1);
    if (size == 1) {
      tool = "observe";
      args = std::move(observation);
    } else
      args = Json{{"action", "navigate"}, {"url", words[1]}};
  } else if (command == "click" || command == "dblclick") {
    need(size >= 2, "Incorrect command arguments; see help");
    if (size != 3 || !numeric(words[1]) || !numeric(words[2]))
      args = Json{{"action", command == "click" ? "click" : "doubleclick"},
                  {"ref", control(words, 1, size)}};
    else
      args = Json{{"action", "mouse"},
                  {"event", command == "click" ? "click" : "doubleclick"},
                  {"x", number(words[1])},
                  {"y", number(words[2])}};
  } else if (command == "fill" || command == "type") {
    need(size >= 3, "Incorrect command arguments; see help");
    args =
        Json{{"action", command}, {"ref", control(words, 1, size - 1)}, {"value", words[size - 1]}};
  } else if (command == "clear" || command == "hover" || command == "focus" || command == "check" ||
             command == "uncheck") {
    args = Json{{"action", command}, {"ref", control(words, 1, size)}};
  } else if (command == "select") {
    need(size >= 3, "Incorrect command arguments; see help");
    // select combobox "Size" in "EX-2" "Large": a role, a name and a place before the values.
    const auto one = [&](std::size_t at) {
      return at + (at + 2 < size && suitecut::outline_role(words[at]) ? 2 : 1);
    };
    auto first = one(1);
    while (first + 2 < size && words[first] == "in") first = one(first + 1);
    Json::array values;
    for (auto i = first; i < size; ++i) values.emplace_back(words[i]);
    args = Json{
        {"action", "select"}, {"ref", control(words, 1, first)}, {"values", std::move(values)}};
  } else if (command == "press") {
    need(size >= 2, "Incorrect command arguments; see help");
    args = Json{{"action", "press"}, {"key", words[1]}};
    if (size > 2) args["ref"] = control(words, 2, size);
  } else if (command == "scroll") {
    arity(1, 2);
    args = Json{{"action", "mouse"},
                {"event", "wheel"},
                {"deltaY", number(words[1])},
                {"deltaX", size == 3 ? number(words[2]) : 0}};
  } else if (command == "move") {
    arity(2, 3);
    args = Json{
        {"action", "mouse"}, {"event", "move"}, {"x", number(words[1])}, {"y", number(words[2])}};
    if (size == 4) args["steps"] = integer(words[3]);
  } else if (command == "down" || command == "up") {
    arity(0, 1);
    args = Json{{"action", "mouse"}, {"event", command}, {"button", size == 2 ? words[1] : "left"}};
  } else if (command == "drag") {
    arity(2, 5);
    args["action"] = "drag";
    if (size == 3) {
      args["source"] = ref(words[1]);
      args["target"] = ref(words[2]);
    } else {
      need(size == 5 || size == 6, "Coordinate drag requires X1 Y1 X2 Y2 [STEPS]");
      args["from"] = Json{{"x", number(words[1])}, {"y", number(words[2])}};
      args["to"] = Json{{"x", number(words[3])}, {"y", number(words[4])}};
      args["steps"] = size == 6 ? integer(words[5]) : Json(20);
    }
  } else if (command == "wait") {
    tool = "wait";
    need(size >= 2, "Incorrect command arguments; see help");
    if (words[1] == "changed") {
      arity(1, 1);
      args["changed"] = true;
    } else {
      need(size >= 3, "Incorrect command arguments; see help");
      if (words[1] == "text" || words[1] == "url") {
        arity(2, 2);
        args[words[1]] = words[2];
      } else {
        args["ref"] = control(words, 1, size - 1);
        args["state"] = words[size - 1];
      }
    }
  } else if (command == "dialog") {
    arity(1, 2);
    need(words[1] == "accept" || words[1] == "dismiss", "Dialog action must be accept or dismiss");
    args = Json{{"action", "dialog"}, {"accept", words[1] == "accept"}};
    if (size == 3) args["promptText"] = words[2];
  } else if (command == "batch") {
    arity(1, 1);
    const auto steps = Json::parse(words[1]);
    need(steps.is_array(), "Batch requires a JSON array of steps; see help");
    Json::array actions;
    for (const auto& step : steps.as_array()) actions.push_back(batch_step(step));
    args["actions"] = std::move(actions);
  } else if (command == "tabs") {
    tool = "pages";
    arity(0, 2);
    args["action"] = size == 1 ? "list" : words[1];
    if (size > 1) {
      need(words[1] == "list" || words[1] == "new" || words[1] == "switch" || words[1] == "close",
           "Unknown tabs action");
      if (words[1] == "new") {
        if (size == 3) args["url"] = words[2];
      } else if (words[1] == "switch" || words[1] == "close") {
        arity(2, 2);
        args["pageId"] = integer(words[2]);
      } else
        arity(1, 1);
    }
  } else if (command == "viewport") {
    tool = "viewport";
    arity(2, 2);
    args = Json{{"width", integer(words[1])}, {"height", integer(words[2])}};
  } else if (command == "read") {
    tool = "read";
    if (size > 1) {
      need(words[1] == "table" || words[1] == "list", "read takes table or list; see help");
      args["as"] = words[1];
      for (std::size_t i = 2; i < size; ++i) {
        if (words[i] == "scroll")
          args["scroll"] = true;
        else if ((words[i] == "find" || words[i] == "match") && i + 1 < size) {
          args[words[i]] = words[i + 1];
          ++i;
        } else {
          need(words[i] != "find" && words[i] != "match", "read find and match take a TEXT");
          auto end = i + 1;
          while (end < size && words[end] != "scroll" && words[end] != "find" &&
                 words[end] != "match")
            ++end;
          args["ref"] = control(words, i, end);
          i = end - 1;
        }
      }
    }
  } else if (command == "get") {
    tool = "get";
    need(size >= 2, "Incorrect command arguments; see help");
    args["kind"] = words[1];
    if (size > 2) args["ref"] = control(words, 2, size);
  } else if (command == "call") {
    arity(2, 2);
    tool = words[1];
    args = Json::parse(words[2]);
    need(args.is_object(), "call arguments must be a JSON object");
  } else
    throw std::invalid_argument("Unknown command: " + command + "; see help");
  if ((tool == "act" || tool == "wait") && !args.contains("response")) args["response"] = response;
  return Json{{"tool", tool}, {"arguments", std::move(args)}};
}
Json save_output(const Json& reply, const std::string& requested, const std::string& files_root) {
  if (!reply.contains("ok") || !reply.at("ok").as_bool()) return reply;
  const auto& result = reply.at("result");
  if (result.is_object() && result.contains("ok") && !result.at("ok").as_bool()) return reply;
  std::string bytes, mime = "application/json", path = requested;
  if (result.is_object() && result.contains("base64")) {
    const auto& encoded = result.at("base64").as_string();
    need(encoded.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()) &&
             encoded.size() % 4 == 0,
         "Invalid screenshot encoding length");
    bytes.resize(encoded.size() / 4 * 3);
    const auto size = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
                                      reinterpret_cast<const unsigned char*>(encoded.data()),
                                      static_cast<int>(encoded.size()));
    need(size >= 0, "Invalid screenshot encoding");
    std::size_t actual = static_cast<std::size_t>(size);
    if (!encoded.empty() && encoded.back() == '=') --actual;
    if (encoded.size() > 1 && encoded[encoded.size() - 2] == '=') --actual;
    bytes.resize(actual);
    mime = result.at("mimeType").as_string();
  } else {
    need(!path.empty(), "Output path is required");
    bytes = result.dump();
    bytes += '\n';
  }
#ifndef _WIN32
  const auto stamp = std::to_string(::getpid()) + "-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  if (!files_root.empty()) {
    // Relative paths are taken in the root; outside it, .., a link or an
    // existing file are refused, as for the session's own tools.
    path =
        suitecut::FilesRoot(files_root)
            .check(path.empty() ? "screenshot-" + stamp + ".png" : path, suitecut::FileUse::create);
  } else {
    if (path.empty())
      path = "/tmp/suitecut-capture-" + std::to_string(::getuid()) + "-" + stamp + ".png";
    path = std::filesystem::absolute(path).lexically_normal().string();
  }
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) throw std::runtime_error("Cannot exclusively create output file");
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const auto n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      ::close(fd);
      ::unlink(path.c_str());
      throw std::runtime_error("Output write failed");
    }
    offset += static_cast<std::size_t>(n);
  }
  if (::close(fd) < 0) {
    ::unlink(path.c_str());
    throw std::runtime_error("Output close failed");
  }
  return Json{{"ok", true},
              {"result", Json{{"path", path}, {"mimeType", mime}, {"bytes", bytes.size()}}}};
#else
  throw std::runtime_error("Exclusive CLI artifacts require POSIX");
#endif
}
// A script often calls a command's name (browser.snapshot, browser.open) where the tool here has
// another (observe, navigate).
std::string not_selected(const std::string& name, const Json& catalog) {
  const auto named = [&](const Json& tools) {
    return std::any_of(tools.as_array().begin(), tools.as_array().end(),
                       [&](const auto& tool) { return tool.at("name") == Json(name); });
  };
  std::string group = "all";
  for (const auto* each : {"media", "debug", "state", "network", "devtools"})
    if (named(suitecut::agent_tool_catalog(each))) group = each;
  std::string out = named(suitecut::agent_tool_catalog("all"))
                        ? "The tool " + name +
                              " is outside the selected capability groups; --tools " + group +
                              " selects it. The tools here are "
                        : "There is no tool named " + name + ". The tools here are ";
  for (const auto& tool : catalog.as_array())
    out += (out.ends_with("are ") ? "" : ", ") + tool.at("name").as_string();
  return out;
}
}  // namespace suitecut::control
