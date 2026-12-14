// SPDX-License-Identifier: MIT
// suitecut-native-control's files root. An MCP client and the command line are
// an agent's, whatever a page it reads tells it, so the files their calls name
// stay in one directory: mcp.files, or NAME.files for a named session, in the
// private session directory unless --files-root names another or says off. It
// runs the control program as an MCP server and as named-session commands
// against the session fake engine; nothing here is a browser.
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
std::vector<Json> logged(const std::string& profile, const char* name) {
  std::vector<Json> out;
  std::ifstream in(profile + "/commands.log");
  std::string line;
  while (std::getline(in, line))
    if (!line.empty()) {
      auto command = Json::parse(line);
      if (command.at("command") == Json(name)) out.push_back(std::move(command));
    }
  return out;
}

// The command line: a named session, one invocation per command.
void command_line(const std::string& scratch) {
  char made[] = "/tmp/sc-cli-XXXXXX";
  require(::mkdtemp(made) != nullptr, "session directory");
  const std::string directory = made;
  const auto profile = scratch + "/cli-profile";
  std::filesystem::create_directories(profile);
  const auto cli = [&](const std::vector<std::string>& words) {
    std::string command = shell_quoted(control) + " --session-dir " + shell_quoted(directory) +
                          " --session files --tools core,network";
    for (const auto& word : words) command += " " + shell_quoted(word);
    const auto [status, text] = run({"/bin/sh", "-c", command + " 2>&1"});
    const auto line = text.substr(0, text.find('\n'));
    try {
      return std::pair{status, Json::parse(line)};
    } catch (...) {
      return std::pair{status, Json{{"output", text}}};
    }
  };
  const auto failed = [](const std::pair<int, Json>& reply, const std::string& why) {
    return reply.first != 0 && reply.second.dump().find(why) != std::string::npos;
  };
  // open starts the session and observes, which the fake engine cannot do;
  // status says whether it started.
  const auto running = [&] {
    const auto status = cli({"status"});
    return status.first == 0 && status.second.at("result").at("running") == Json(true);
  };
  cli({"--backend", "cef", "--browser", engine, "--profile", profile, "open"});
  check(running(), "a named session opens on the fake engine");
  const auto root = std::filesystem::canonical(directory).string() + "/files.files";
  check(std::filesystem::is_directory(root),
        "its files root is NAME.files in the private session directory");
  std::ofstream(root + "/inside.txt") << "in";
  const auto upload = [](const std::string& path) {
    return Json{{"target", Json{{"kind", "css"}, {"value", "input"}}},
                {"files", Json::array{Json(path)}}}
        .dump();
  };
  check(failed(cli({"call", "upload", upload("/etc/hosts")}), "files root"),
        "an upload outside the root is refused");
  check(failed(cli({"call", "upload", upload("../x")}), "may not use .."),
        "an upload that climbs out is refused");
  const auto inside = cli({"call", "upload", upload("inside.txt")});
  const auto forms_sent = logged(profile, "form");
  check(inside.first == 0 && forms_sent.size() == 1 &&
            forms_sent.front().at("files").at(0).at("path") == Json(root + "/inside.txt"),
        "a file in the root uploads by its resolved path", inside.second);
  const auto save = [](const std::string& path) {
    return Json{{"fields", Json{{"action", "saveAs"}, {"downloadId", "d"}, {"path", path}}}}.dump();
  };
  check(failed(cli({"call", "download", save(scratch + "/escaped.bin")}), "files root") &&
            !std::filesystem::exists(scratch + "/escaped.bin"),
        "a download saved outside the root is refused");
  cli({"call", "download", save("saved.bin")});
  const auto saves = logged(profile, "download");
  check(saves.size() == 1 && saves.front().at("path") == Json(root + "/saved.bin") &&
            saves.front().at("root") == Json(root),
        "a download saved in the root reaches the engine with the root, for the engine to check",
        Json(Json::array(saves.begin(), saves.end())));
  check(failed(cli({"screenshot", "--output", scratch + "/shot.png"}), "files root") &&
            !std::filesystem::exists(scratch + "/shot.png"),
        "--output outside the root is refused");
  const auto shot = cli({"screenshot", "--output", "shot.png"});
  check(shot.first == 0 && shot.second.at("result").at("path") == Json(root + "/shot.png") &&
            std::filesystem::is_regular_file(root + "/shot.png") && !shot.second.contains("files"),
        "--output in the root is written there", shot.second);
  check(failed(cli({"screenshot", "--output", "shot.png"}), "Already exists"),
        "--output never replaces a file");
  const auto plain = cli({"screenshot"});
  check(plain.first == 0 &&
            plain.second.at("result").at("path").as_string().starts_with(root + "/screenshot-"),
        "a screenshot with no --output goes in the root", plain.second);
  check(failed(cli({"--files-root", "off", "snapshot"}), "takes effect when the session starts"),
        "a later command cannot lift the root");
  check(cli({"--files-root", root, "screenshot", "--output", "again.png"}).first == 0 &&
            std::filesystem::is_regular_file(root + "/again.png"),
        "naming the session's own root again is accepted");
  cli({"close"});

  // A host that trusts its agent opens with --files-root off.
  cli({"--backend", "cef", "--browser", engine, "--profile", profile, "--files-root", "off",
       "open"});
  check(running(), "a session opens with --files-root off");
  const auto outside = scratch + "/outside-cli.png";
  const auto anywhere = cli({"screenshot", "--output", outside});
  check(anywhere.first == 0 && std::filesystem::is_regular_file(outside),
        "with --files-root off, --output goes where it is asked", anywhere.second);
  cli({"close"});
  std::filesystem::remove_all(directory);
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
    std::cerr << "-- command_line\n";
    command_line(scratch);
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
