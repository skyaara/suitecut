// SPDX-License-Identifier: MIT
// suitecut-session: one SuiteCut engine that people and agents use together,
// for an app that embeds the browser in its own window. The same program is
// also built as suitecut-shared-session, the name embedding apps already run.
//
// The worker owns the engine and serves its private Unix socket (see
// control_session.hpp for framing and startup), speaking protocol 0 and
// protocol 1 (protocol.hpp).
#include "bundled_tools.hpp"
#include "control_session.hpp"
#include "protocol.hpp"
#include "suitecut/agent.hpp"
#include "suitecut/agent_tools.hpp"

#include <iostream>
#include <limits>

#ifndef SUITECUT_SESSION_VERSION
#define SUITECUT_SESSION_VERSION "0.0.0"
#endif

namespace {
using suitecut::Json;

int usage() {
  std::cerr << "usage: suitecut-session --session NAME --browser /absolute/suitecut-browser "
               "--profile /absolute/profile [--scale 1|2] [--view-fps 1-240]\n"
               "       [--session-dir DIR] [--idle-ms N] [--tools GROUPS] [--code on|off]\n"
               "       [--allow-schemes LIST] [--grants optional|required] [--ffmpeg FILE]\n"
               "       [--ffprobe FILE] [--files-root DIR] [--protocol-0 on|off]\n"
               "       [--protocol-1 on|off]\n"
               "       start|status|close\n"
               "       suitecut-session --version --json\n";
  return 2;
}

bool on_off(const std::string& value, const std::string& flag) {
  if (value == "on") return true;
  if (value == "off") return false;
  throw std::invalid_argument(flag + " is on or off");
}

std::set<std::string> schemes_in(const std::string& list) {
  std::set<std::string> out;
  for (std::size_t begin = 0; begin <= list.size();) {
    const auto end = list.find(',', begin);
    const auto scheme =
        list.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    if (scheme.empty() ||
        scheme.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789+.-") != std::string::npos)
      throw std::invalid_argument("--allow-schemes lists lower-case URL schemes, comma-separated");
    out.insert(scheme);
    if (end == std::string::npos) break;
    begin = end + 1;
  }
  return out;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    suitecut::session::HostOptions host;
    host.launch.backend = suitecut::BrowserBackend::cef;
    // Tabs draw at 1 until a view shows one, then at the view's scale (view_scale, 2 unless
    // --scale says otherwise). A screenshot is at the tab's scale at that moment: CSS pixels
    // for a tab nobody watches, the view's scale while one shows it.
    host.launch.scale = 1;
    host.launch.host_events = true;  // loading, titles, cursors and IME for hosts' windows
    // A shared session holds many people's and agents' tabs, few of them on
    // screen: the engine hides every page nothing needs, as Chrome does with
    // background tabs, and shows it again for any command or viewer.
    host.launch.hide_background_pages = true;
    // The session reads tabs, dialogs, downloads and crashes from the engine's
    // events and drops the rest, and no agent tool waits on a request event:
    // the engine need not send request events nor keep every one of them.
    host.launch.network_events = false;
    suitecut::session::ServiceOptions service;
    suitecut::control::SessionOptions session;
    session.idle_ms = 30 * 60 * 1000;
    std::string command;
    bool version = false, json = false;
    // The recording tool's media helpers: the pair a runtime keeps beside this
    // program, unless --ffmpeg or --ffprobe names another.
    const auto bin = suitecut::control::executable_directory(argv[0]);
    host.ffmpeg = suitecut::control::bundled_tool(bin, "ffmpeg");
    host.ffprobe = suitecut::control::bundled_tool(bin, "ffprobe");
    for (int i = 1; i < argc; ++i) {
      const std::string argument = argv[i];
      auto value = [&]() -> std::string {
        if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + argument);
        return argv[++i];
      };
      if (argument == "--session")
        session.name = value();
      else if (argument == "--session-dir")
        session.directory = value();
      else if (argument == "--browser")
        host.launch.executable = value();
      else if (argument == "--profile")
        host.launch.profile = value();
      else if (argument == "--scale") {
        // The number is checked as it was given: narrowed first, 4294967297 would pass as 1.
        const auto scale = Json::parse(value()).as_int();
        if (scale != 1 && scale != 2) throw std::invalid_argument("--scale is 1 or 2");
        host.view_scale = static_cast<int>(scale);
      }
      else if (argument == "--view-fps") {
        const auto fps = Json::parse(value()).as_int();
        if (fps < 1 || fps > 240) throw std::invalid_argument("--view-fps is 1 to 240");
        host.view_fps = static_cast<int>(fps);
      } else if (argument == "--idle-ms") {
        const auto idle = Json::parse(value()).as_int();
        if (idle < std::numeric_limits<int>::min() || idle > std::numeric_limits<int>::max())
          throw std::invalid_argument("--idle-ms is out of range");
        session.idle_ms = static_cast<int>(idle);
      } else if (argument == "--tools")
        host.tools = value();
      else if (argument == "--code")
        host.code = on_off(value(), argument);
      else if (argument == "--ffmpeg")
        host.ffmpeg = value();
      else if (argument == "--ffprobe")
        host.ffprobe = value();
      else if (argument == "--files-root")
        host.files_root = value();
      else if (argument == "--allow-schemes")
        host.schemes = schemes_in(value());
      else if (argument == "--grants") {
        const auto mode = value();
        if (mode != "optional" && mode != "required") return usage();
        service.grants_required = mode == "required";
      } else if (argument == "--protocol-0")
        service.protocol0 = on_off(value(), argument);
      else if (argument == "--protocol-1")
        service.protocol1 = on_off(value(), argument);
      else if (argument == "--version")
        version = true;
      else if (argument == "--json")
        json = true;
      else if (argument == "start" || argument == "status" || argument == "close") {
        if (!command.empty()) return usage();
        command = argument;
      } else
        return usage();
    }
    if (version) {
      if (!json) {
        std::cout << suitecut::session::service_name << ' ' << SUITECUT_SESSION_VERSION << '\n';
        return 0;
      }
      std::cout << Json{{"name", suitecut::session::service_name},
                        {"version", SUITECUT_SESSION_VERSION},
                        {"protocols", Json{{"session", Json::array{Json(0), Json(1)}}}}}
                       .dump()
                << '\n';
      return 0;
    }
    if (session.name.empty() || command.empty()) return usage();
    if (!service.protocol0 && !service.protocol1)
      throw std::invalid_argument("Turn on at least one protocol");
    if (command == "start" && (host.launch.executable.empty() || host.launch.profile.empty()))
      return usage();
    // Fails here, before a worker starts, if a group is unknown.
    (void)suitecut::agent_tool_catalog(host.tools);
    // Response bodies are kept for reading only where an agent can read them: with the
    // network group, or with devtools (Network.getResponseBody), or all. Without those the
    // engine keeps none (--suitecut-private-bodies=off: no second network agent per page and no
    // DevTools response buffers), about 370 MB of the network service's and the renderers'
    // memory on eight busy sites.
    if (host.tools.find("network") == std::string::npos &&
        host.tools.find("devtools") == std::string::npos &&
        host.tools.find("all") == std::string::npos)
      host.launch.response_bodies = false;
    // Agents' files: NAME.files beside the session's socket, private to this
    // user like that directory, unless --files-root names another.
    if (command == "start" && host.files_root.empty())
      host.files_root =
          suitecut::control::session_directory(session) + "/" + session.name + ".files";
    // Made and checked here, before any engine starts: a bad one fails start.
    if (command == "start") (void)suitecut::FilesRoot(host.files_root);
    service.session = session.name;
    service.idle_ms = session.idle_ms;
    auto worker = [&](int listener, int ready) {
      suitecut::session::Host state(host);
      suitecut::session::Protocols protocols(state, service);
      suitecut::control::serve_shared_session(
          session, listener, ready, 0,
          [&](suitecut::control::Peer& peer, const Json& message) {
            return protocols.Handle(peer, message);
          },
          [&](suitecut::control::Peer& peer) { protocols.Closed(peer); }, [&] { state.Close(); },
          [&] { return state.Alive(); });
    };
    const auto tool = command == "close" ? "_session_close" : "_session_status";
    const auto reply = suitecut::control::session_request(
        session, Json{{"request", Json{{"tool", tool}}}}, command == "start", worker);
    std::cout << reply.dump() << '\n';
    return reply.at("ok").as_bool() ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
