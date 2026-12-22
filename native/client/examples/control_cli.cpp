// SPDX-License-Identifier: MIT
#include "control_cli.hpp"
#include "suitecut/agent.hpp"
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
  need(value.size() > 1 && value[0] == 'e' &&
           value.find_first_not_of("0123456789", 1) == std::string::npos,
       "Use an eN ref from the latest observation");
  return value;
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
  if (tool == "act") {
    need(!out.contains("actions"), "A batch cannot hold another batch");
    return out;
  }
  need(tool == "wait" || (tool == "observe" && !out.contains("mode")),
       "A batch step is an action, a wait, a snapshot or a find; run other commands on their own");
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
  if (word == "--full" || word == "--compact" || word == "--outline")
    options["format"] = word.substr(2);
  else if (word == "--interactive" || word == "--urls" || word == "--delta" || word == "--boxes")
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
std::string cli_help() {
  return "Native browser control: one C++ engine behind CLI, JSONL and MCP.\n"
         "Start: suitecut-native-control --session NAME --browser /absolute/browser open [URL]\n"
         "Then:  suitecut-native-control --session NAME COMMAND [ARGS]\n"
         "Core commands:\n"
         "  snapshot [--interactive] [--urls] [--scope CSS] [--find TEXT] [--frame ID]\n"
         "           [--compact|--full|--delta] [--boxes]\n"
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
         "Batch: steps in one call, each written as its command:\n"
         "  batch "
         "'[[\"fill\",\"e5\",\"Ada\"],[\"click\",\"e7\"],[\"wait\",\"text\",\"Saved\"],["
         "\"snapshot\"]]'\n"
         "  or as act's fields, {\"action\":\"fill\",\"ref\":\"e5\",\"value\":\"Ada\"}. It stops "
         "at a failure.\n"
         "Discovery: help [core|network|state|debug|media|all], tools [GROUP], profiles,\n"
         "  api [GROUP]   the tools as the TypeScript API that code scripts call\n"
         "Advanced: --tools GROUP call TOOL JSON_ARGUMENTS\n"
         "A snapshot is an outline: the page as indented text in reading order, one line per\n"
         "control, heading, landmark and text. A control's line ends in [ref=eN]; pass eN.\n"
         "--interactive leaves out text, except around controls that read the same;\n"
         "--find keeps matching lines and their containers.\n"
         "Output: one JSON line; --text prints the outline after it as plain text.\n"
         "After an action the reply holds what changed in the outline: + new lines, - gone\n"
         "lines, and the unmarked lines they sit inside. snapshot --delta gives the same.\n"
         "  --response changes|outline|compact|delta|full|none; --output FILE saves exclusively.\n"
         "Files: every file a command names (an upload, a download, --output) must be in the\n"
         "  session's files root, NAME.files in the session directory; a relative path is taken\n"
         "  there. open --files-root DIR|off sets it when the session starts.\n"
         "Sessions: --idle-ms MS (default600000), --timeout-ms MS, --session-dir DIR.\n"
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
    arity(1, 2);
    if (size == 2)
      args = Json{{"action", command == "click" ? "click" : "doubleclick"}, {"ref", ref(words[1])}};
    else
      args = Json{{"action", "mouse"},
                  {"event", command == "click" ? "click" : "doubleclick"},
                  {"x", number(words[1])},
                  {"y", number(words[2])}};
  } else if (command == "fill" || command == "type") {
    arity(2, 2);
    args = Json{{"action", command}, {"ref", ref(words[1])}, {"value", words[2]}};
  } else if (command == "clear" || command == "hover" || command == "focus" || command == "check" ||
             command == "uncheck") {
    arity(1, 1);
    args = Json{{"action", command}, {"ref", ref(words[1])}};
  } else if (command == "select") {
    need(size >= 3, "Incorrect command arguments; see help");
    Json::array values;
    for (std::size_t i = 2; i < size; ++i) values.emplace_back(words[i]);
    args = Json{{"action", "select"}, {"ref", ref(words[1])}, {"values", std::move(values)}};
  } else if (command == "press") {
    arity(1, 2);
    args = Json{{"action", "press"}, {"key", words[1]}};
    if (size == 3) args["ref"] = ref(words[2]);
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
    arity(1, 2);
    if (words[1] == "changed") {
      arity(1, 1);
      args["changed"] = true;
    } else {
      arity(2, 2);
      if (words[1] == "text" || words[1] == "url")
        args[words[1]] = words[2];
      else {
        args["ref"] = ref(words[1]);
        args["state"] = words[2];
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
        } else
          args["ref"] = ref(words[i]);
      }
    }
  } else if (command == "get") {
    tool = "get";
    arity(1, 2);
    args["kind"] = words[1];
    if (size == 3) args["ref"] = ref(words[2]);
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
}  // namespace suitecut::control
