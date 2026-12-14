// SPDX-License-Identifier: MIT
// suitecut-native-control's files root. An MCP client is an agent, whatever a
// page it reads tells it, so the files its calls name stay in one directory:
// mcp.files in the private session directory unless --files-root names another
// or says off. It runs the control program as an MCP server against the session
// fake engine; nothing here is a browser.
//
// usage: control_files_test CONTROL FAKE_ENGINE
#include <filesystem>
#include <fstream>

#include "session_harness.hpp"

using namespace session_test;

namespace {
std::string control, engine;

using session_test::check;
void check(bool condition, const std::string& description, const Json& detail) {
  check(condition, condition ? description : description + ": " + detail.dump());
}

std::string shell_quoted(const std::string& text) {
  std::string out = "'";
  for (const char c : text) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

// One MCP conversation: initialize, then each call as tools/call. The server
// reads them all from standard input and exits at its end. Replies by id.
std::vector<Json> mcp(const std::string& scratch, const std::string& profile,
                      const std::vector<std::string>& flags, const std::vector<Json>& calls) {
  const auto input = scratch + "/requests.jsonl";
  {
    std::ofstream out(input);
    out << Json{{"jsonrpc", "2.0"},
                {"id", 0},
                {"method", "initialize"},
                {"params", Json{{"protocolVersion", "2025-11-25"}}}}
               .dump()
        << '\n';
    for (std::size_t i = 0; i < calls.size(); ++i)
      out << Json{{"jsonrpc", "2.0"},
                  {"id", static_cast<std::int64_t>(i + 1)},
                  {"method", "tools/call"},
                  {"params", calls[i]}}
                 .dump()
          << '\n';
  }
  std::filesystem::create_directories(profile);
  std::string command = shell_quoted(control) + " --mcp --backend cef --browser " +
                        shell_quoted(engine) + " --profile " + shell_quoted(profile);
  for (const auto& flag : flags) command += " " + shell_quoted(flag);
  command += " < " + shell_quoted(input);
  const auto [status, text] = run({"/bin/sh", "-c", command});
  check(status == 0, "the MCP server exits cleanly at the end of its input: " + text);
  std::vector<Json> replies(calls.size() + 1);
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.empty()) continue;
    const auto reply = Json::parse(line);
    const auto id = reply.at("id").as_int();
    require(id >= 0 && static_cast<std::size_t>(id) < replies.size(), "a reply to a request");
    replies[static_cast<std::size_t>(id)] = reply;
  }
  return replies;
}

Json tool(const char* name, Json arguments) {
  return Json{{"name", name}, {"arguments", std::move(arguments)}};
}
// A tool error that says |why|.
bool refused(const Json& reply, const std::string& why = "files root") {
  return reply.is_object() && reply.contains("result") &&
         reply.at("result").at("isError") == Json(true) &&
         reply.at("result").dump().find(why) != std::string::npos;
}
bool succeeded(const Json& reply) {
  return reply.is_object() && reply.contains("result") &&
         reply.at("result").at("isError") == Json(false);
}
std::vector<Json> forms(const std::string& profile) {
  std::vector<Json> out;
  std::ifstream in(profile + "/commands.log");
  std::string line;
  while (std::getline(in, line))
    if (!line.empty()) {
      auto command = Json::parse(line);
      if (command.at("command") == Json("form")) out.push_back(std::move(command));
    }
  return out;
}
std::string instructions(const Json& initialized) {
  return initialized.at("result").at("instructions").as_string();
}

void confined(const std::string& scratch) {
  const auto given = scratch + "/agent-files", profile = scratch + "/confined-profile";
  std::filesystem::create_directories(given);
  const auto root = std::filesystem::canonical(given).string();
  std::ofstream(root + "/inside.txt") << "in";
  std::ofstream(scratch + "/outside.txt") << "out";
  require(::symlink((scratch + "/outside.txt").c_str(), (root + "/link.txt").c_str()) == 0,
          "a link to a file outside");
  const Json input{{"kind", "css"}, {"value", "input"}};
  const auto upload = [&](const std::string& path) {
    return tool("upload", Json{{"target", input}, {"files", Json::array{Json(path)}}});
  };
  const auto replies = mcp(
      scratch, profile, {"--tools", "core,network,media", "--files-root", given},
      {upload(scratch + "/outside.txt"), upload("/etc/hosts"), upload("../outside.txt"),
       upload("link.txt"),
       tool("download",
            Json{{"fields", Json{{"action", "saveAs"}, {"downloadId", "d"}, {"path", "/tmp/x"}}}}),
       tool("recording",
            Json{{"fields",
                  Json{{"action", "start"}, {"path", "clip.webm"}, {"ffmpegPath", "/bin/sh"}}}}),
       upload("inside.txt")});
  check(instructions(replies[0]).find("must be in " + root + ".") != std::string::npos,
        "the server's instructions name the files root", replies[0]);
  const std::pair<const char*, const char*> cases[] = {
      {"an absolute path outside the root", "files root"},
      {"a system file", "files root"},
      {"a relative path that climbs out", "may not use .."},
      {"a link in the root", "symbolic link"},
      {"a download saved outside the root", "files root"},
      {"a program the agent names", "names a program"}};
  for (std::size_t i = 1; i <= 6; ++i)
    check(refused(replies[i], cases[i - 1].second),
          std::string("an MCP agent's call naming ") + cases[i - 1].first + " is refused",
          replies[i]);
  check(succeeded(replies[7]), "a file in the root uploads", replies[7]);
  const auto sent = forms(profile);
  check(sent.size() == 1 && sent.front().at("files").at(0).at("path") == Json(root + "/inside.txt"),
        "only that upload reached the engine, by its resolved path",
        Json(Json::array(sent.begin(), sent.end())));
}

void default_root(const std::string& scratch) {
  // The session directory must be private; mkdtemp makes it so.
  char made[] = "/tmp/sc-ctl-XXXXXX";
  require(::mkdtemp(made) != nullptr, "session directory");
  const std::string directory = made;
  const auto replies = mcp(scratch, scratch + "/default-profile", {"--session-dir", directory},
                           {tool("upload", Json{{"target", Json{{"kind", "css"}, {"value", "i"}}},
                                                {"files", Json::array{Json("/etc/hosts")}}})});
  const auto root = std::filesystem::canonical(directory).string() + "/mcp.files";
  check(instructions(replies[0]).find(root) != std::string::npos &&
            std::filesystem::is_directory(root),
        "an MCP server's files root is mcp.files in its private session directory", replies[0]);
  check(refused(replies[1]), "and holds its agent to it", replies[1]);
  std::filesystem::remove_all(directory);
}

void off(const std::string& scratch) {
  const auto profile = scratch + "/off-profile";
  const auto outside = scratch + "/outside.txt";
  const auto replies = mcp(scratch, profile, {"--files-root", "off"},
                           {tool("upload", Json{{"target", Json{{"kind", "css"}, {"value", "i"}}},
                                                {"files", Json::array{Json(outside)}}})});
  check(instructions(replies[0]).find("Files:") == std::string::npos,
        "without a files root the instructions name none");
  const auto sent = forms(profile);
  check(succeeded(replies[1]) && sent.size() == 1 &&
            sent.front().at("files").at(0).at("path") == Json(outside),
        "--files-root off takes paths as given", replies[1]);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: control_files_test CONTROL FAKE_ENGINE\n";
    return 2;
  }
  control = argv[1];
  engine = argv[2];
  char made[] = "/tmp/sc-ctl-files-XXXXXX";
  if (!::mkdtemp(made)) return 1;
  const std::string scratch = made;
  try {
    std::cerr << "-- confined\n";
    confined(scratch);
    std::cerr << "-- default_root\n";
    default_root(scratch);
    std::cerr << "-- off\n";
    off(scratch);
  } catch (const std::exception& error) {
    std::cerr << "ERROR: " << error.what() << " (after: " << last_check << ")\n";
    std::filesystem::remove_all(scratch);
    return 1;
  }
  std::filesystem::remove_all(scratch);
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "control_files_test: all checks passed\n";
  return 0;
}
