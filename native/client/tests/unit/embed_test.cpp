// SPDX-License-Identifier: MIT
// embed.h against the session service and the session fake engine: runtime
// inspection, starting and joining a session, tabs, views and frames (macOS),
// input, grants and agent calls, and the event cursor. Only the C API is
// used, as an embedding app would.
//
// usage: embed_test SERVICE FAKE_ENGINE
#include <algorithm>
#include <cstddef>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <sys/un.h>
#include <fstream>
#include <set>
#include <thread>

#include "session_harness.hpp"
#include "suitecut/embed.h"

#ifdef __APPLE__
#include <IOSurface/IOSurfaceRef.h>
#endif

using namespace session_test;
namespace fs = std::filesystem;

namespace {
std::string service_binary, engine_binary;
fs::path root;

std::string refusal(const sc_error& error) {
  char code[64];
  sc_error_refusal(&error, code, sizeof code);
  return code;
}
std::string text(sc_json* json) {
  size_t size = 0;
  const char* data = sc_json_data(json, &size);
  std::string out(data ? data : "", size);
  sc_json_destroy(json);
  return out;
}
Json tabs(sc_session* session) {
  sc_json* listed = nullptr;
  sc_error error;
  require(sc_tab_list(session, &listed, &error) == SC_OK,
          std::string("list tabs: ") + error.message);
  return Json::parse(text(listed)).at("tabs");
}
// Whether this connection's catalogue lists the tool.
bool has_tool(sc_session* session, const std::string& name) {
  sc_json* tools = nullptr;
  sc_error error;
  require(sc_agent_catalog(session, &tools, &error) == SC_OK,
          std::string("read the catalog: ") + error.message);
  const auto listed = Json::parse(text(tools));  // text() frees it
  for (const auto& tool : listed.at("tools").as_array())
    if (tool.at("name") == Json(name)) return true;
  return false;
}
std::vector<Json> commands(const fs::path& profile) {
  std::vector<Json> out;
  std::ifstream in(profile / "commands.log");
  std::string line;
  while (std::getline(in, line))
    if (!line.empty()) out.push_back(Json::parse(line));
  return out;
}
// A runtime directory as an app would install one, here from the build.
fs::path make_runtime(const std::string& name, const std::string& service) {
  const auto dir = root / name;
  fs::create_directories(dir);
  fs::create_symlink(service, dir / "suitecut-session");
  fs::create_symlink(engine_binary, dir / "suitecut-browser");
  return dir;
}

void runtime() {
  const auto dir = make_runtime("runtime", service_binary);
  sc_runtime_options options;
  sc_runtime_options_init(&options);
  sc_runtime_info info;
  sc_runtime_info_init(&info);
  sc_error error;
  const auto path = dir.string();
  options.path = path.c_str();
  check(sc_runtime_inspect(&options, &info, &error) == SC_OK,
        std::string("inspect a runtime: ") + error.message);
  check(info.protocol == 1 && info.protocol_min == 0 && info.protocol_max == 1,
        "the service speaks protocols 0 and 1");
  check(info.service_version[0] != 0 && !info.signature_verified,
        "a version, and no signature checked when none was asked");
  check(fs::path(info.engine_path).filename() == "suitecut-browser" &&
            fs::path(info.service_path).filename() == "suitecut-session",
        "the runtime's programs are found");
  options.protocol_min = options.protocol_max = 2;
  check(sc_runtime_inspect(&options, &info, &error) == SC_UNSUPPORTED,
        "no shared protocol is SC_UNSUPPORTED");

  // A service from before protocol 1 does not know --version.
  const auto old_dir = root / "old-runtime";
  fs::create_directories(old_dir);
  {
    std::ofstream script(old_dir / "suitecut-session");
    script << "#!/bin/sh\necho usage >&2\nexit 2\n";
  }
  fs::permissions(old_dir / "suitecut-session", fs::perms::owner_all);
  fs::create_symlink(engine_binary, old_dir / "suitecut-browser");
  sc_runtime_options_init(&options);
  const auto old_path = old_dir.string();
  options.path = old_path.c_str();
  check(sc_runtime_inspect(&options, &info, &error) == SC_UNSUPPORTED && info.protocol_max == 0,
        "an old service is protocol 0 only, which a protocol 1 app cannot use");

  const auto missing = (root / "nowhere").string();
  options.path = missing.c_str();
  check(sc_runtime_inspect(&options, &info, &error) == SC_ERROR,
        "a directory without the programs is an error");
  options.path = "relative";
  check(sc_runtime_inspect(&options, &info, &error) == SC_INVALID_ARGUMENT,
        "a relative path is invalid");

  options.path = path.c_str();
  options.signing_requirement =
      "anchor apple generic and certificate leaf[subject.OU] = \"ABCDE12345\"";
#ifdef __APPLE__
  check(sc_runtime_inspect(&options, &info, &error) == SC_ERROR && !info.signature_verified,
        "unsigned programs fail a signing requirement");
#else
  check(sc_runtime_inspect(&options, &info, &error) == SC_UNSUPPORTED,
        "signing requirements are macOS only");
#endif
  sc_runtime_options bad = options;
  bad.abi_version = 99;
  check(sc_runtime_inspect(&bad, &info, &error) == SC_INVALID_ARGUMENT,
        "a wrong ABI version is refused");
}

struct Opened {
  sc_session* session = nullptr;
  sc_status status = SC_ERROR;
  sc_error error{};
};
Opened open(const sc_runtime_info* runtime, const std::string& owner,
            sc_session_role role = SC_ROLE_HOST, const char* grant = nullptr, bool start = false,
            uint32_t flags = 0) {
  static const auto dir = (root / "run").string(), profile = (root / "profile").string();
  sc_session_options options;
  sc_session_options_init(&options);
  options.runtime = runtime;
  options.name = "embed";
  options.directory = dir.c_str();
  options.profile = profile.c_str();
  options.owner = owner.c_str();
  options.role = role;
  options.grant = grant;
  options.client_name = "embed_test";
  options.scale = 2;
  options.timeout_ms = 10000;
  options.flags = flags | (start ? SC_SESSION_START : 0u);
  Opened opened;
  opened.status = sc_session_open(&options, &opened.session, &opened.error);
  return opened;
}

void session_flow() {
  const auto dir = make_runtime("session-runtime", service_binary);
  fs::create_directory(root / "run", root);
  fs::permissions(root / "run", fs::perms::owner_all);
  fs::create_directory(root / "profile");
  sc_runtime_options options;
  sc_runtime_options_init(&options);
  const auto path = dir.string();
  options.path = path.c_str();
  sc_runtime_info info;
  sc_runtime_info_init(&info);
  sc_error error;
  require(sc_runtime_inspect(&options, &info, &error) == SC_OK, "inspect");

  check(open(&info, "host").status == SC_CLOSED,
        "joining a session that is not running is SC_CLOSED");
  {
    // A socket path AF_UNIX cannot hold is refused before anything starts.
    const auto deep = (root / std::string(120, 'd')).string();
    sc_session_options options;
    sc_session_options_init(&options);
    options.runtime = &info;
    options.name = "embed";
    options.directory = deep.c_str();
    const auto profile = (root / "profile").string();
    options.profile = profile.c_str();
    options.owner = "host";
    options.flags = SC_SESSION_START;
    sc_session* session = nullptr;
    const auto limit = std::to_string(sizeof(sockaddr_un{}.sun_path) - 1);
    check(sc_session_open(&options, &session, &error) == SC_INVALID_ARGUMENT && !session &&
              std::string(error.message).find("at most " + limit) != std::string::npos,
          std::string("an overlong socket path names the limit: ") + error.message);
    check(!fs::exists(deep), "an overlong socket path starts nothing");
  }
  auto host_opened = open(&info, "host", SC_ROLE_HOST, nullptr, true);
  require(host_opened.status == SC_OK,
          std::string("start a session: ") + host_opened.error.message);
  sc_session* host = host_opened.session;
  sc_json* described = nullptr;
  require(sc_session_describe(host, &described, &error) == SC_OK, "describe");
  const auto hello = Json::parse(text(described));
  check(hello.at("protocol") == Json(1) && hello.at("role") == Json("host") &&
            hello.at("engine").at("pid").as_int() > 0,
        "the hello names protocol 1, the role and the engine");
  check(open(&info, "bad owner!").status == SC_INVALID_ARGUMENT,
        "an unsafe owner is refused before connecting");

  // Tabs.
  sc_tab tab;
  sc_tab_init(&tab);
  require(sc_tab_open(host, "https://a.test/", 0, &tab, &error) == SC_OK,
          std::string("open a tab: ") + error.message);
  const int page = tab.page;
  check(page > 1 && tab.control == SC_CONTROL_UNCLAIMED, "a host's tab opens unclaimed");
  check(tabs(host).as_array().size() == 1, "the owner lists its tab");
  auto other = open(&info, "someone-else");
  require(other.status == SC_OK, "join as another owner");
  check(tabs(other.session).as_array().empty(), "another owner sees none of these tabs");
  check(sc_tab_close(other.session, page, &error) == SC_REFUSED && refusal(error) == "unknown_page",
        "another owner cannot close the tab: unknown_page");
  check(sc_tab_open(host, "file:///etc/passwd", 0, &tab, &error) == SC_REFUSED &&
            refusal(error) == "invalid_url",
        "a scheme the session does not allow is refused");
  check(sc_tab_navigate(host, page, "https://b.test/", &tab, &error) == SC_OK &&
            tab.control == SC_CONTROL_HUMAN,
        "navigating takes the tab for the person");
  const auto taken = tab.generation;
  check(sc_tab_history(host, page, SC_HISTORY_BACK, &tab, &error) == SC_OK, "history back");
  check(sc_tab_release(host, page, &tab, &error) == SC_OK && tab.control == SC_CONTROL_UNCLAIMED &&
            tab.generation > taken,
        "releasing hands the tab back, with a new generation");
  check(sc_tab_take(host, page, &tab, &error) == SC_OK && tab.control == SC_CONTROL_HUMAN, "take");
  const auto shot = (root / "shot.png").string();
  check(sc_tab_screenshot(host, page, shot.c_str(), &error) == SC_OK && fs::file_size(shot) == 8,
        std::string("a screenshot is written to a file: ") + error.message);

  // Agents: a grant, the person's tab refused, the agent's own tab driven.
  char token[65];
  require(sc_session_grant(host, "core,debug", 0, token, sizeof token, &error) == SC_OK,
          std::string("grant: ") + error.message);
  check(std::strlen(token) == 64, "a grant token is 64 hex characters");
  auto agent = open(nullptr, "host", SC_ROLE_AGENT, token);
  require(agent.status == SC_OK,
          std::string("an agent joins with the grant: ") + agent.error.message);
  sc_json* reply = nullptr;
  const char* arguments = "{\"expression\":\"1\"}";
  check(sc_agent_call(agent.session, page, "evaluate", arguments, std::strlen(arguments), 0, 0,
                      &reply, &error) == SC_REFUSED &&
            refusal(error) == "human_in_control",
        "an agent is refused on the person's tab: human_in_control");
  sc_tab mine;
  sc_tab_init(&mine);
  require(sc_tab_open(agent.session, nullptr, 0, &mine, &error) == SC_OK,
          "an agent opens its own tab");
  check(mine.control == SC_CONTROL_AGENT, "an agent's tab is the agent's");
  check(sc_agent_call(agent.session, mine.page, "evaluate", arguments, std::strlen(arguments),
                      mine.generation, 0, &reply, &error) == SC_OK,
        std::string("the agent drives its tab: ") + error.message);
  if (reply) check(Json::parse(text(reply)).contains("result"), "a call answers with its result");
  check(sc_agent_call(agent.session, mine.page, "evaluate", arguments, std::strlen(arguments),
                      mine.generation + 5, 0, &reply, &error) == SC_REFUSED &&
            refusal(error) == "stale_generation",
        "a stale generation is refused");
  sc_json* catalog = nullptr;
  check(sc_agent_catalog(agent.session, &catalog, &error) == SC_OK &&
            !Json::parse(text(catalog)).at("tools").as_array().empty(),
        "the agent reads its catalog");
  // Raw DevTools is a group this service was not started with (no SC_SESSION_DEVTOOLS):
  // the debug grant does not carry it, and a grant that names it adds nothing.
  const auto has_raw = [](sc_session* session) {
    bool found = false;
    for (const auto* name : {"devtools", "submit", "result", "cancel"})
      found = has_tool(session, name) || found;
    return found;
  };
  check(has_tool(agent.session, "evaluate") && !has_raw(agent.session),
        "a debug grant has evaluate and none of the raw protocol tools");
  const char* raw = "{\"method\":\"Browser.getVersion\"}";
  check(sc_agent_call(agent.session, mine.page, "devtools", raw, std::strlen(raw), mine.generation,
                      0, &reply, &error) == SC_REFUSED &&
            refusal(error) == "unknown_tool",
        "an agent's raw DevTools call is refused in a session started without the group: "
        "unknown_tool");
  // `submit` forwards any engine command family, the devtools one included.
  const char* via = "{\"family\":\"devtools\",\"fields\":{\"method\":\"Browser.getVersion\"}}";
  check(sc_agent_call(agent.session, mine.page, "submit", via, std::strlen(via), mine.generation, 0,
                      &reply, &error) == SC_REFUSED &&
            refusal(error) == "unknown_tool",
        "a debug grant cannot reach raw DevTools through submit: unknown_tool");
  {
    char wide[65];
    require(sc_session_grant(host, "core,devtools", 0, wide, sizeof wide, &error) == SC_OK,
            std::string("a grant that names devtools: ") + error.message);
    auto named = open(nullptr, "host", SC_ROLE_AGENT, wide);
    require(named.status == SC_OK, std::string("its agent joins: ") + named.error.message);
    check(!has_raw(named.session),
          "a grant cannot add raw DevTools to a session started without it");
    sc_session_close(named.session, 0, &error);
    sc_session_destroy(named.session);
  }
  check(sc_session_grant(agent.session, nullptr, 0, token, sizeof token, &error) == SC_REFUSED,
        "an agent cannot grant");
  require(sc_session_grant(host, nullptr, 0, token, sizeof token, &error) == SC_OK,
          "a second grant");
  auto revoked = open(nullptr, "host", SC_ROLE_AGENT, token);
  require(revoked.status == SC_OK, "a second agent joins");
  check(sc_session_revoke(host, token, &error) == SC_OK, "revoke");
  check(
      sc_tab_list(revoked.session, &reply, &error) == SC_REFUSED && refusal(error) == "not_granted",
      "a revoked grant stops the agent's next call");

  // Events: the first is a resync, then this owner's changes.
  sc_event* event = nullptr;
  require(sc_session_next_event(host, 2000, &event, &error) == SC_OK,
          std::string("first event: ") + error.message);
  check(sc_event_kind_of(event) == SC_EVENT_RESYNC, "the first event is a resync");
  sc_event_destroy(event);
  sc_tab_release(host, page, &tab, &error);
  bool changed = false;
  while (sc_session_next_event(host, 2000, &event, &error) == SC_OK) {
    changed = changed ||
              (sc_event_kind_of(event) == SC_EVENT_TAB_CHANGED && sc_event_page(event) == page);
    sc_event_destroy(event);
    if (changed) break;
  }
  check(changed, "releasing the tab is a tab.changed event for it");
  check(sc_session_next_event(host, 200, &event, &error) == SC_TIMEOUT, "a quiet cursor times out");

  // An input-only view: no frames, but input reaches the engine.
  const auto profile = root / "profile";
  sc_view_options view_options;
  sc_view_options_init(&view_options);
  view_options.page = page;
  view_options.css_width = 640;
  view_options.css_height = 480;
  sc_view* input_view = nullptr;
  require(sc_view_attach(host, &view_options, &input_view, &error) == SC_OK,
          std::string("an input-only view: ") + error.message);
  sc_pointer_event pointer;
  sc_pointer_event_init(&pointer);
  pointer.x = 10;
  pointer.y = 20;
  check(sc_view_pointer(input_view, &pointer, &error) == SC_OK, "a move");
  pointer.action = SC_POINTER_DOWN;
  check(sc_view_pointer(input_view, &pointer, &error) == SC_OK, "a press");
  pointer.action = SC_POINTER_UP;
  check(sc_view_pointer(input_view, &pointer, &error) == SC_OK, "a release");
  sc_wheel_event wheel;
  sc_wheel_event_init(&wheel);
  wheel.delta_y = -40;
  check(sc_view_wheel(input_view, &wheel, &error) == SC_OK, "a wheel");
  sc_key_event key;
  sc_key_event_init(&key);
  key.key = "Enter";
  check(sc_view_key(input_view, &key, &error) == SC_OK, "a key down");
  key.down = 0;
  check(sc_view_key(input_view, &key, &error) == SC_OK, "a key up");
  check(sc_view_text(input_view, "h\xc3\xa9", 3, &error) == SC_OK, "text");
  // Moves from several threads at once all succeed; waiting ones coalesce.
  std::vector<std::thread> movers;
  std::atomic<int> moved{0};
  for (int t = 0; t < 4; ++t)
    movers.emplace_back([&, t] {
      for (int i = 0; i < 50; ++i) {
        sc_pointer_event move;
        sc_pointer_event_init(&move);
        move.x = t * 100 + i;
        move.y = i;
        sc_error ignored;
        if (sc_view_pointer(input_view, &move, &ignored) == SC_OK) ++moved;
      }
    });
  for (auto& mover : movers) mover.join();
  check(moved == 200, "concurrent moves all succeed");
  int inputs = 0, moves = 0, viewports = 0;
  bool typed = false;
  for (const auto& command : commands(profile)) {
    if (command.at("command") == Json("viewport") && command.at("width") == Json(640)) ++viewports;
    if (command.at("command") != Json("input")) continue;
    ++inputs;
    if (command.at("action") == Json("move")) ++moves;
    if (command.at("action") == Json("insertText") && command.at("text") == Json("h\xc3\xa9"))
      typed = true;
  }
  check(viewports == 1 && typed && inputs >= 7, "the view's size and input reached the engine");
  check(moves <= 204, "moves are sent at most once each");
  check(sc_view_pointer(nullptr, &pointer, &error) == SC_INVALID_ARGUMENT,
        "a null view is invalid");
  sc_screen screen;
  sc_screen_init(&screen);
  check(sc_view_set_screen(input_view, &screen, &error) == SC_INVALID_ARGUMENT,
        "a screen has sides");
  screen.width = 1512;
  screen.height = 982;
  screen.view_x = 40;
  screen.view_y = 90;
  check(sc_view_set_screen(input_view, &screen, &error) == SC_OK,
        std::string("a view's screen: ") + error.message);
  screen.available_y = 38;
  check(sc_view_set_screen(input_view, &screen, &error) == SC_INVALID_ARGUMENT,
        "a free part has sides");
  screen.available_width = 1512;
  screen.available_height = 900;
  check(sc_view_set_screen(input_view, &screen, &error) == SC_OK &&
            sc_view_set_screen(input_view, nullptr, &error) == SC_OK,
        "a screen with a free part, and none again");
  std::vector<Json> screens;
  for (const auto& command : commands(profile))
    if (command.at("command") == Json("screen")) screens.push_back(command);
  check(screens.size() == 3 && screens[0].at("screen").at("width") == Json(1512) &&
            !screens[0].contains("available") && screens[0].at("position").at("y") == Json(90) &&
            screens[1].at("available").at("height") == Json(900) && !screens[2].contains("screen"),
        "the engine is told each");
  sc_view_destroy(input_view);

  // Frames.
  sc_surface_sink sink;
  sc_surface_sink_init(&sink);
  view_options.sink = &sink;
  view_options.css_width = 400;
  view_options.css_height = 300;
  sc_view* view = nullptr;
#ifdef __APPLE__
  require(sc_view_attach(host, &view_options, &view, &error) == SC_OK,
          std::string("attach a library sink: ") + error.message);
  sc_frame frame;
  sc_frame_init(&frame);
  check(sc_view_next_frame(view, 5000, &frame, &error) == SC_OK,
        std::string("a frame arrives: ") + error.message);
  check(frame.width == 800 && frame.height == 600 && frame.pixel_format == SC_PIXEL_NV12_FULL_601 &&
            frame.surface,
        "the frame is the CSS size times the scale, in 420f, with its surface");
  if (frame.surface) {
    const auto surface = static_cast<IOSurfaceRef>(frame.surface);
    check(IOSurfaceGetWidth(surface) == 800 && IOSurfaceIsInUse(surface),
          "the surface is in use while the frame is held");
  }
  sc_frame_release(&frame);
  check(!frame.surface, "releasing clears the frame");
  std::this_thread::sleep_for(500ms);
  check(sc_view_next_frame(view, 200, &frame, &error) == SC_TIMEOUT,
        "a forged frame from another process is dropped");
  check(sc_view_resize(view, 300, 200, &error) == SC_OK, "resize");
  check(sc_view_next_frame(view, 5000, &frame, &error) == SC_OK && frame.width == 600 &&
            frame.height == 400 && frame.received >= 2,
        "after a resize the frames have the new size");
  sc_frame_release(&frame);
  sc_view* second = nullptr;
  check(sc_view_attach(host, &view_options, &second, &error) == SC_REFUSED &&
            refusal(error) == "view_busy",
        "a second viewer is refused while one is attached");
  view_options.replace = 1;
  check(sc_view_attach(host, &view_options, &second, &error) == SC_OK,
        "replace takes the view over");
  sc_view_destroy(second);
  check(sc_view_detach(view, &error) == SC_OK, "detach");
  sc_view_destroy(view);
  sink.kind = SC_SINK_MACH_BOOTSTRAP;
  sink.name = "bad name";
  check(sc_view_attach(host, &view_options, &view, &error) == SC_REFUSED &&
            refusal(error) == "invalid_request",
        "an unsafe bootstrap name is refused");
#else
  check(sc_view_attach(host, &view_options, &view, &error) == SC_UNSUPPORTED,
        "library sinks are macOS only");
  sink.kind = SC_SINK_MACH_BOOTSTRAP;
  sink.name = "com.example.receiver";
  check(sc_view_attach(host, &view_options, &view, &error) == SC_UNSUPPORTED,
        "Mach sinks are macOS only");
#endif

  // Host events and prompts.
  {
    check(
        open(nullptr, "host", SC_ROLE_HOST, nullptr, false, 1u << 31).status == SC_INVALID_ARGUMENT,
        "an unknown session flag is refused");
    auto prompts = open(nullptr, "host", SC_ROLE_HOST, nullptr, false, SC_SESSION_PROMPTS);
    require(prompts.status == SC_OK,
            std::string("a host that answers prompts joins: ") + prompts.error.message);
    sc_json* described = nullptr;
    require(sc_session_describe(host, &described, &error) == SC_OK, "describe");
    const auto hello = Json::parse(text(described));
    std::set<std::string> capabilities;
    for (const auto& name : hello.at("capabilities").as_array())
      capabilities.insert(name.as_string());
    check(capabilities.contains("tabs.stop") && capabilities.contains("input.ime") &&
              capabilities.contains("prompts"),
          "the session lists host events");
    // Drain to now, so what follows is this section's.
    while (sc_session_next_event(host, 100, &event, &error) == SC_OK) sc_event_destroy(event);
    sc_tab loaded;
    sc_tab_init(&loaded);
    require(sc_tab_open(host, "https://embed.test/", 0, &loaded, &error) == SC_OK,
            std::string("open: ") + error.message);
    bool finished = false, titled = false;
    while ((!finished || !titled) && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      if (sc_event_page(event) == loaded.page) {
        size_t size = 0;
        const char* data = sc_event_json(event, &size);  // before reading size
        const auto body = Json::parse(std::string_view(data, size));
        if (sc_event_kind_of(event) == SC_EVENT_TAB_LOADING && body.at("loading") == Json(false))
          finished = true;
        if (sc_event_kind_of(event) == SC_EVENT_TAB_TITLE &&
            body.at("title") == Json("Title of https://embed.test/"))
          titled = true;
      }
      sc_event_destroy(event);
    }
    check(finished && titled,
          "loading and title arrive as SC_EVENT_TAB_LOADING and SC_EVENT_TAB_TITLE");
    check(sc_tab_stop(host, loaded.page, &loaded, &error) == SC_OK &&
              loaded.control == SC_CONTROL_HUMAN,
          "sc_tab_stop answers and takes the tab");
    // Certificates: a page's own, and a loopback server's refused one.
    sc_tab secured;
    sc_tab_init(&secured);
    require(sc_tab_open(host, "https://embed.test/certified", 0, &secured, &error) == SC_OK,
            std::string("open a page with a certificate: ") + error.message);
    bool certified = false;
    while (!certified && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      certified = sc_event_kind_of(event) == SC_EVENT_TAB_CERTIFICATE &&
                  sc_event_page(event) == secured.page;
      sc_event_destroy(event);
    }
    sc_json* shown = nullptr;
    require(sc_tab_certificate(host, secured.page, &shown, &error) == SC_OK,
            std::string("certificate: ") + error.message);
    size_t shown_size = 0;
    const char* shown_data = sc_json_data(shown, &shown_size);
    const auto certificate = Json::parse(std::string_view(shown_data, shown_size));
    sc_json_destroy(shown);
    check(certified && certificate.at("certificate").at("sha256") == Json("aa11"),
          "a page's certificate is SC_EVENT_TAB_CERTIFICATE and sc_tab_certificate");
    sc_tab_navigate(host, secured.page, "https://localhost:9000/selfsigned", nullptr, &error);
    check(sc_tab_accept_certificate(host, secured.page, "https://localhost:9001", "bb22", &error) ==
              SC_REFUSED,
          "a certificate is accepted only for the origin it was refused for");
    check(sc_tab_accept_certificate(host, secured.page, "https://localhost:9000", "bb22", &error) ==
              SC_OK,
          std::string("sc_tab_accept_certificate accepts it: ") + error.message);
    sc_tab_navigate(host, secured.page, "https://embed.test/idle", nullptr, &error);
    // Refused while the page is still loading.
    sc_sleep_options rules;
    sc_sleep_options_init(&rules);
    check(rules.sound_ms == SC_SLEEP_DEFAULT && rules.wake_ms == SC_SLEEP_DEFAULT && !rules.ignore,
          "a sleep's rules start as the engine's own");
    rules.ignore = 16;
    check(sc_tab_sleep(host, secured.page, &rules, &secured, &error) == SC_INVALID_ARGUMENT,
          "an unknown reason to ignore is refused");
    rules.ignore = SC_SLEEP_IGNORE_PDF | SC_SLEEP_IGNORE_CHANGES;
    rules.leave_ms = 0;
    auto idle = sc_tab_sleep(host, secured.page, &rules, &secured, &error);
    for (int i = 0; i < 100 && idle == SC_REFUSED; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      idle = sc_tab_sleep(host, secured.page, &rules, &secured, &error);
    }
    check(idle == SC_OK, std::string("sc_tab_sleep puts a tab to sleep: ") + error.message);
    sc_json* sleepers = nullptr;
    require(sc_tab_list(host, &sleepers, &error) == SC_OK, "list with a sleeping tab");
    size_t sleepers_size = 0;
    const char* sleepers_data = sc_json_data(sleepers, &sleepers_size);
    bool sleeps = false;
    const auto sleeper_tabs = Json::parse(std::string_view(sleepers_data, sleepers_size));
    for (const auto& tab : sleeper_tabs.at("tabs").as_array())
      if (tab.at("page") == Json(secured.page)) sleeps = tab.at("sleeping") == Json(true);
    sc_json_destroy(sleepers);
    check(sleeps, "and sc_tab_list says that it sleeps");
    check(sc_tab_mute(host, secured.page, true, &secured, &error) == SC_OK,
          std::string("sc_tab_mute mutes a sleeping tab: ") + error.message);
    sc_tab_close(host, secured.page, &error);
    sc_tab_release(host, loaded.page, &loaded, &error);

    sc_view_options ime_options;
    sc_view_options_init(&ime_options);
    ime_options.page = loaded.page;
    sc_view* typing = nullptr;
    require(sc_view_attach(host, &ime_options, &typing, &error) == SC_OK, "an input view for IME");
    sc_ime_composition composition;
    sc_ime_composition_init(&composition);
    composition.text = "\xe3\x81\x8b";  // か
    composition.size = 3;
    composition.selection_start = composition.selection_end = 1;
    check(sc_view_ime_set(typing, &composition, &error) == SC_OK,
          std::string("sc_view_ime_set: ") + error.message);
    composition.replace_start = 0;
    composition.replace_end = 1;
    check(sc_view_ime_commit(typing, &composition, &error) == SC_OK, "sc_view_ime_commit");
    check(sc_view_ime_cancel(typing, &error) == SC_OK, "sc_view_ime_cancel");
    composition.selection_start = 2;
    composition.selection_end = 1;
    check(sc_view_ime_set(typing, &composition, &error) == SC_INVALID_ARGUMENT,
          "a backwards selection is invalid");
    check(sc_view_edit(typing, SC_EDIT_SELECT_ALL, &error) == SC_OK &&
              sc_view_edit(typing, SC_EDIT_COPY, &error) == SC_OK,
          "sc_view_edit");
    check(sc_view_edit(typing, static_cast<sc_edit_command>(99), &error) == SC_INVALID_ARGUMENT,
          "an unknown edit is invalid");
    std::vector<std::string> ops;
    for (const auto& command : commands(profile))
      if (command.at("command") == Json("host") && command.at("pageId") == Json(loaded.page) &&
          command.at("action") != Json("prompts"))
        ops.push_back(command.at("action").as_string() + ":" +
                      (command.contains("op")     ? command.at("op").as_string()
                       : command.contains("edit") ? command.at("edit").as_string()
                                                  : ""));
    check(ops == std::vector<std::string>{"stop:", "ime:set", "ime:commit", "ime:cancel",
                                          "edit:selectAll", "edit:copy"},
          "stop, IME and edits reach the engine in order");
    sc_view_destroy(typing);
    sc_tab_release(host, loaded.page, &loaded, &error);

    // Zoom, find in page, the pointer leaving the view, modifiers on pointer
    // and wheel events, and trackpad wheel phases.
    check(capabilities.contains("input.pointer.leave") &&
              capabilities.contains("input.modifiers") && capabilities.contains("find"),
          "the session lists input.pointer.leave, input.modifiers and find");
    sc_view* viewer = nullptr;
    require(sc_view_attach(host, &ime_options, &viewer, &error) == SC_OK, "an input view");
    double factor = 0;
    check(sc_view_zoom(viewer, SC_ZOOM_IN, 0, &factor, &error) == SC_OK && factor == 1.1,
          "sc_view_zoom in takes Chrome's next step");
    check(sc_view_zoom(viewer, SC_ZOOM_SET, 1.5, &factor, &error) == SC_OK && factor == 1.5 &&
              sc_view_zoom(viewer, SC_ZOOM_GET, 0, &factor, &error) == SC_OK && factor == 1.5,
          "sc_view_zoom sets and reads a factor");
    check(sc_view_zoom(viewer, SC_ZOOM_SET, 9, &factor, &error) == SC_INVALID_ARGUMENT,
          "a zoom factor out of range is invalid");
    sc_view_zoom(viewer, SC_ZOOM_RESET, 0, nullptr, &error);
    check(sc_view_find(viewer, SC_FIND_START, "needle", SC_FIND_MATCH_CASE, &error) == SC_OK,
          std::string("sc_view_find start: ") + error.message);
    bool found = false;
    while (!found && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      if (sc_event_kind_of(event) == SC_EVENT_VIEW_FIND && sc_event_page(event) == loaded.page) {
        size_t size = 0;
        const char* data = sc_event_json(event, &size);  // before reading size
        const auto body = Json::parse(std::string_view(data, size));
        found = body.at("text") == Json("needle") && body.at("matches") == Json(3);
      }
      sc_event_destroy(event);
    }
    check(found, "find results arrive as SC_EVENT_VIEW_FIND");
    check(sc_view_find(viewer, SC_FIND_NEXT, nullptr, 0, &error) == SC_OK &&
              sc_view_find(viewer, SC_FIND_STOP, nullptr, SC_FIND_CLEAR, &error) == SC_OK,
          "sc_view_find next and stop");
    check(sc_view_find(viewer, SC_FIND_START, "", 0, &error) == SC_INVALID_ARGUMENT,
          "a search with no text is invalid");
    sc_pointer_event press;
    sc_pointer_event_init(&press);
    press.action = SC_POINTER_DOWN;
    press.x = 5;
    press.y = 6;
    press.modifiers = SC_MODIFIER_META | SC_MODIFIER_SHIFT;
    check(sc_view_pointer(viewer, &press, &error) == SC_OK, "a Cmd-Shift press");
    press.action = SC_POINTER_UP;
    press.modifiers = 0;
    check(sc_view_pointer(viewer, &press, &error) == SC_OK, "a release with nothing held");
    press.action = SC_POINTER_LEAVE;
    press.modifiers = SC_MODIFIERS_FROM_KEYS;
    check(sc_view_pointer(viewer, &press, &error) == SC_OK, "the pointer leaves the view");
    sc_wheel_event swipe;
    sc_wheel_event_init(&swipe);
    swipe.delta_y = 2.5;
    swipe.precise = 1;
    swipe.phase = SC_WHEEL_PHASE_BEGAN;
    swipe.modifiers = SC_MODIFIER_CONTROL;
    check(sc_view_wheel(viewer, &swipe, &error) == SC_OK, "a trackpad wheel");
    swipe.phase = SC_WHEEL_PHASE_NONE;
    swipe.momentum = SC_WHEEL_PHASE_MAY_BEGIN;
    check(sc_view_wheel(viewer, &swipe, &error) == SC_INVALID_ARGUMENT,
          "a momentum phase that does not exist is invalid");
    // An app built with the first header sends the structs without the
    // fields added since: they are still taken, and those fields not read.
    sc_pointer_event old_press;
    sc_pointer_event_init(&old_press);
    old_press.struct_size = offsetof(sc_pointer_event, modifiers);
    old_press.modifiers = 0xDEAD;  // past the old struct: never read
    old_press.x = 7;
    old_press.y = 8;
    sc_wheel_event old_wheel;
    sc_wheel_event_init(&old_wheel);
    old_wheel.struct_size = offsetof(sc_wheel_event, precise);
    old_wheel.phase = static_cast<sc_wheel_phase>(77);  // past the old struct: never read
    old_wheel.delta_y = 1;
    check(sc_view_pointer(viewer, &old_press, &error) == SC_OK &&
              sc_view_wheel(viewer, &old_wheel, &error) == SC_OK,
          std::string("older pointer and wheel structs are taken: ") + error.message);
    // A size between the first and today's, as a release between them would have: the fields it
    // covers are read and the rest are not.
    sc_wheel_event between;
    sc_wheel_event_init(&between);
    between.struct_size = offsetof(sc_wheel_event, momentum);
    between.precise = 1;
    between.phase = SC_WHEEL_PHASE_CHANGED;
    between.momentum = static_cast<sc_wheel_phase>(77);
    between.delta_y = 3.5;
    check(sc_view_wheel(viewer, &between, &error) == SC_OK,
          std::string("a wheel struct from between two releases is taken: ") + error.message);
    old_press.struct_size = offsetof(sc_pointer_event, modifiers) + 1;
    check(sc_view_pointer(viewer, &old_press, &error) == SC_INVALID_ARGUMENT,
          "a size no release can have is invalid");
    old_press.struct_size = sizeof old_press + 8;
    check(sc_view_pointer(viewer, &old_press, &error) == SC_INVALID_ARGUMENT,
          "a struct larger than this library knows is invalid");
    sc_view_destroy(viewer);
    sc_tab_release(host, loaded.page, &loaded, &error);
    Json down, up, leave, trackpad, old_move, between_wheel;
    std::vector<std::string> host_ops;
    for (const auto& command : commands(profile)) {
      if (command.at("pageId") != Json(loaded.page)) continue;
      if (command.at("command") == Json("host"))
        host_ops.push_back(command.at("action").as_string());
      if (command.at("command") != Json("input")) continue;
      const auto action = command.at("action");
      if (action == Json("down")) down = command;
      if (action == Json("up")) up = command;
      if (action == Json("leave")) leave = command;
      if (action == Json("wheel") && command.contains("phase"))
        (command.at("phase") == Json("changed") ? between_wheel : trackpad) = command;
      if (action == Json("move") && command.at("x").as_double() == 7) old_move = command;
    }
    check(down.is_object() && down.at("modifiers") == Json(12) && up.is_object() &&
              up.at("modifiers") == Json(0),
          "a press's and a release's modifiers reach the engine");
    check(leave.is_object() && !leave.contains("x"), "the leave reaches the engine");
    check(trackpad.is_object() && trackpad.at("precise") == Json(true) &&
              trackpad.at("phase") == Json("began") && trackpad.at("modifiers") == Json(2) &&
              trackpad.at("deltaY") == Json(2.5),
          "a trackpad wheel's precision, phase and modifiers reach the engine");
    check(between_wheel.is_object() && between_wheel.at("precise") == Json(true) &&
              between_wheel.at("deltaY") == Json(3.5),
          "the fields an in-between struct covers reach the engine");
    check(old_move.is_object() && !old_move.contains("modifiers"),
          "an older struct's event carries no modifiers");
    check(std::count(host_ops.begin(), host_ops.end(), "zoom") >= 4 &&
              std::count(host_ops.begin(), host_ops.end(), "find") >= 3,
          "zoom and find reach the engine");

#ifdef __APPLE__
    // Menus: a view attached with menus gets the page's context menu as an
    // event and answers it.
    sc_surface_sink menu_sink;
    sc_surface_sink_init(&menu_sink);
    sc_view_options menu_options;
    sc_view_options_init(&menu_options);
    menu_options.page = loaded.page;
    menu_options.sink = &menu_sink;
    menu_options.menus = 1;
    sc_view* menu_view = nullptr;
    require(sc_view_attach(host, &menu_options, &menu_view, &error) == SC_OK,
            std::string("a view with menus: ") + error.message);
    sc_pointer_event right;
    sc_pointer_event_init(&right);
    right.action = SC_POINTER_DOWN;
    right.button = SC_BUTTON_RIGHT;
    right.x = 30;
    right.y = 40;
    require(sc_view_pointer(menu_view, &right, &error) == SC_OK, "a right press");
    int32_t menu = 0;
    while (!menu && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      if (sc_event_kind_of(event) == SC_EVENT_VIEW_MENU && sc_event_page(event) == loaded.page) {
        size_t size = 0;
        const char* data = sc_event_json(event, &size);  // before reading size
        const auto body = Json::parse(std::string_view(data, size));
        if (body.at("state") == Json("opened") && body.at("kind") == Json("context"))
          menu = static_cast<int32_t>(body.at("menu").as_int());
      }
      sc_event_destroy(event);
    }
    check(menu > 0, "a context menu arrives as SC_EVENT_VIEW_MENU");
    check(sc_view_menu_answer(menu_view, menu, 100, &error) == SC_OK,
          std::string("sc_view_menu_answer: ") + error.message);
    check(sc_view_menu_answer(menu_view, menu, -1, &error) == SC_REFUSED &&
              refusal(error) == "menu_closed",
          "a menu answered twice is menu_closed");
    right.action = SC_POINTER_UP;
    sc_view_pointer(menu_view, &right, &error);
    sc_view_destroy(menu_view);
    sc_tab_release(host, loaded.page, &loaded, &error);
    // An app built with the first header attaches without the menus field.
    menu_options.struct_size = offsetof(sc_view_options, menus);
    menu_options.menus = 1;  // past the old struct: never read
    require(sc_view_attach(host, &menu_options, &menu_view, &error) == SC_OK,
            std::string("older view options are taken: ") + error.message);
    sc_view_destroy(menu_view);
#endif
    sc_view_options input_only;
    sc_view_options_init(&input_only);
    input_only.page = loaded.page;
    input_only.menus = 1;
    check(sc_view_attach(host, &input_only, &viewer, &error) == SC_INVALID_ARGUMENT,
          "menus need a view with a sink");

    // A dialog, held because a prompt host is connected, answered by the host.
    const char raise[] = R"({"expression":"dialog:confirm:Proceed?"})";
    sc_json* called = nullptr;
    require(sc_agent_call(host, loaded.page, "evaluate", raise, sizeof raise - 1, 0, 0, &called,
                          &error) == SC_OK,
            std::string("raise a dialog: ") + error.message);
    sc_json_destroy(called);
    std::string id;
    while (id.empty() && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      if (sc_event_kind_of(event) == SC_EVENT_PROMPT_OPENED &&
          sc_event_page(event) == loaded.page) {
        size_t size = 0;
        const char* data = sc_event_json(event, &size);  // before reading size
        const auto body = Json::parse(std::string_view(data, size));
        if (body.at("prompt").at("message") == Json("Proceed?"))
          id = body.at("prompt").at("id").as_string();
      }
      sc_event_destroy(event);
    }
    require(!id.empty(), "the dialog is SC_EVENT_PROMPT_OPENED");
    check(sc_prompt_answer_dialog(host, id.c_str(), 0, nullptr, &error) == SC_OK,
          "sc_prompt_answer_dialog");
    check(sc_prompt_answer_dialog(host, id.c_str(), 1, nullptr, &error) == SC_REFUSED &&
              refusal(error) == "prompt_gone",
          "a second answer is prompt_gone");
    bool closed = false;
    while (!closed && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
      if (sc_event_kind_of(event) == SC_EVENT_PROMPT_CLOSED &&
          sc_event_page(event) == loaded.page) {
        size_t size = 0;
        const char* data = sc_event_json(event, &size);  // before reading size
        const auto body = Json::parse(std::string_view(data, size));
        closed = body.at("prompt") == Json(id) && body.at("outcome") == Json("dismissed");
      }
      sc_event_destroy(event);
    }
    check(closed, "the answered dialog is SC_EVENT_PROMPT_CLOSED, dismissed");
    check(sc_prompt_answer_dialog(host, nullptr, 1, nullptr, &error) == SC_INVALID_ARGUMENT,
          "a prompt is named");

    // A person's prompts (item 5), held because the prompts host is a host.
    const auto next_person = [&](const char* expression, const char* kind) {
      const std::string arguments = std::string(R"({"expression":")") + expression + "\"}";
      sc_json* raised = nullptr;
      require(sc_agent_call(host, loaded.page, "evaluate", arguments.data(), arguments.size(), 0, 0,
                            &raised, &error) == SC_OK,
              std::string("raise ") + expression + ": " + error.message);
      sc_json_destroy(raised);
      std::string found;
      while (found.empty() && sc_session_next_event(host, 3000, &event, &error) == SC_OK) {
        if (sc_event_kind_of(event) == SC_EVENT_PROMPT_OPENED &&
            sc_event_page(event) == loaded.page) {
          size_t size = 0;
          const char* data = sc_event_json(event, &size);  // before reading size
          const auto body = Json::parse(std::string_view(data, size));
          if (body.at("prompt").at("kind") == Json(kind))
            found = body.at("prompt").at("id").as_string();
        }
        sc_event_destroy(event);
      }
      return found;
    };
    const auto last_answer = [&] {
      Json found;
      for (const auto& command : commands(profile))
        if (command.at("command") == Json("host") && command.at("action") == Json("answer"))
          found = command;
      return found;
    };
    const auto chosen = root / "chosen.txt";
    std::ofstream(chosen) << "chosen";
    const auto chosen_path = chosen.string();
    auto person = next_person("file:open", "file");
    require(!person.empty(), "a file chooser is SC_EVENT_PROMPT_OPENED");
    const char* relative[] = {"chosen.txt"};
    check(sc_prompt_answer_files(host, person.c_str(), relative, 1, &error) == SC_REFUSED &&
              refusal(error) == "invalid_path",
          "sc_prompt_answer_files refuses a relative path");
    check(sc_prompt_answer_files(host, person.c_str(), nullptr, 0, &error) == SC_INVALID_ARGUMENT,
          "no paths is invalid");
    const char* paths[] = {chosen_path.c_str()};
    check(sc_prompt_answer_files(host, person.c_str(), paths, 1, &error) == SC_OK &&
              last_answer().at("answer").at("paths") == Json(Json::array{Json(chosen_path)}),
          "sc_prompt_answer_files");
    person = next_person("permission:camera", "permission");
    check(sc_prompt_answer_permission(host, person.c_str(), 1, &error) == SC_OK &&
              last_answer().at("answer").at("accept") == Json(true),
          "sc_prompt_answer_permission");
    person = next_person("certificate", "certificate");
    check(sc_prompt_answer_certificate(host, person.c_str(), 0, &error) == SC_OK &&
              last_answer().at("answer").at("index") == Json(0),
          "sc_prompt_answer_certificate");
    person = next_person("auth", "auth");
    check(
        sc_prompt_answer_login(host, person.c_str(), "ann", nullptr, &error) == SC_INVALID_ARGUMENT,
        "a login has a password");
    check(sc_prompt_answer_login(host, person.c_str(), "ann", "pw", &error) == SC_OK &&
              last_answer().at("answer").at("username") == Json("ann"),
          "sc_prompt_answer_login");
    person = next_person("file:save", "file");
    check(sc_prompt_cancel(host, person.c_str(), &error) == SC_OK &&
              last_answer().at("answer") == Json(Json{{"cancel", true}}),
          "sc_prompt_cancel cancels a person's prompt");
    check(sc_prompt_answer_download(host, person.c_str(), nullptr, &error) == SC_INVALID_ARGUMENT,
          "a download answer has a path");
    check(sc_prompt_answer_permission(host, person.c_str(), 1, &error) == SC_REFUSED &&
              refusal(error) == "prompt_gone",
          "an answered prompt is prompt_gone");
    sc_session_close(prompts.session, 0, &error);
    sc_session_destroy(prompts.session);
    check(sc_tab_close(host, loaded.page, &error) == SC_OK, "close the host events tab");
  }

  // Closing: the agent may not shut the session down; the host may.
  check(sc_session_close(agent.session, 1, &error) == SC_REFUSED && refusal(error) == "forbidden",
        "an agent cannot shut the session down");
  check(sc_tab_list(agent.session, &reply, &error) == SC_CLOSED, "but its own handle is closed");
  sc_session_destroy(agent.session);
  sc_session_destroy(revoked.session);
  sc_session_destroy(other.session);
  check(sc_session_close(host, 1, &error) == SC_OK,
        std::string("the host shuts the session down: ") + error.message);
  check(sc_session_close(host, 1, &error) == SC_OK, "close is idempotent");
  check(sc_tab_list(host, &reply, &error) == SC_CLOSED, "a closed session's calls are SC_CLOSED");
  check(eventually([] { return !fs::exists(root / "run" / "embed.sock"); }, 10s),
        "the service withdraws its socket");
  sc_session_destroy(host);
}

// A session started with the devtools group: its host has raw DevTools, and an
// agent has it only from a grant that names it.
void devtools_session() {
  const auto dir = make_runtime("devtools-runtime", service_binary);
  const auto run = root / "devtools-run", profile = root / "devtools-profile";
  fs::create_directory(run);
  fs::permissions(run, fs::perms::owner_all);
  fs::create_directory(profile);
  sc_runtime_options options;
  sc_runtime_options_init(&options);
  const auto path = dir.string();
  options.path = path.c_str();
  sc_runtime_info info;
  sc_runtime_info_init(&info);
  sc_error error;
  require(sc_runtime_inspect(&options, &info, &error) == SC_OK, "inspect");
  const auto run_text = run.string(), profile_text = profile.string();
  const auto join = [&](sc_session_role role, const char* grant, uint32_t flags) {
    sc_session_options session_options;
    sc_session_options_init(&session_options);
    session_options.runtime = &info;
    session_options.name = "raw";
    session_options.directory = run_text.c_str();
    session_options.profile = profile_text.c_str();
    session_options.owner = "host";
    session_options.role = role;
    session_options.grant = grant;
    session_options.client_name = "embed_test";
    session_options.timeout_ms = 10000;
    session_options.flags = flags;
    sc_session* session = nullptr;
    require(sc_session_open(&session_options, &session, &error) == SC_OK,
            std::string("open: ") + error.message);
    return session;
  };
  sc_session* host = join(SC_ROLE_HOST, nullptr, SC_SESSION_START | SC_SESSION_DEVTOOLS);
  const auto granted = [&](const char* groups) {
    char token[65];
    require(sc_session_grant(host, groups, 0, token, sizeof token, &error) == SC_OK,
            std::string("grant ") + groups + ": " + error.message);
    return join(SC_ROLE_AGENT, token, 0);
  };
  sc_session* trusted = granted("core,devtools");
  sc_session* debugging = granted("core,debug");
  sc_session* ungranted = join(SC_ROLE_AGENT, nullptr, 0);
  check(has_tool(host, "devtools") && has_tool(host, "evaluate"),
        "the host of a session started with devtools has raw DevTools");
  check(has_tool(trusted, "devtools") && !has_tool(trusted, "evaluate"),
        "an agent whose grant names devtools has it");
  check(has_tool(debugging, "evaluate") && !has_tool(debugging, "devtools") &&
            !has_tool(debugging, "submit"),
        "an agent with a debug grant has not");
  check(has_tool(ungranted, "evaluate") && !has_tool(ungranted, "devtools") &&
            !has_tool(ungranted, "submit"),
        "an agent that joins without a grant has the session's groups except devtools");

  // The catalogue is what the session enforces.
  sc_tab tab;
  sc_tab_init(&tab);
  require(sc_tab_open(trusted, nullptr, 0, &tab, &error) == SC_OK,
          std::string("the agent opens a tab: ") + error.message);
  const char* raw =
      "{\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"document.title\"}}";
  sc_json* reply = nullptr;
  check(sc_agent_call(trusted, tab.page, "devtools", raw, std::strlen(raw), 0, 0, &reply, &error) ==
            SC_OK,
        std::string("a grant that names devtools reaches raw DevTools: ") + error.message);
  if (reply) sc_json_destroy(reply);
  for (sc_session* without : {debugging, ungranted}) {
    check(sc_agent_call(without, tab.page, "devtools", raw, std::strlen(raw), 0, 0, &reply,
                        &error) == SC_REFUSED &&
              refusal(error) == "forbidden",
          without == debugging ? "a debug grant's raw DevTools call is refused: forbidden"
                               : "an ungranted agent's raw DevTools call is refused: forbidden");
    if (reply) sc_json_destroy(reply);
  }
  for (sc_session* agent : {trusted, debugging, ungranted}) {
    sc_session_close(agent, 0, &error);
    sc_session_destroy(agent);
  }
  check(sc_session_close(host, 1, &error) == SC_OK,
        std::string("the host shuts the session down: ") + error.message);
  sc_session_destroy(host);
}

// A running session of its own, for what ends one.
struct Started {
  sc_runtime_info info;
  std::string run, profile;
  sc_session_options options;
  sc_session* session = nullptr;
  explicit Started(const std::string& name) {
    const auto dir = make_runtime(name + "-runtime", service_binary).string();
    run = (root / (name + "-run")).string();
    profile = (root / (name + "-profile")).string();
    fs::create_directory(run);
    fs::permissions(run, fs::perms::owner_all);
    fs::create_directory(profile);
    sc_runtime_options runtime;
    sc_runtime_options_init(&runtime);
    runtime.path = dir.c_str();
    sc_runtime_info_init(&info);
    sc_error error;
    require(sc_runtime_inspect(&runtime, &info, &error) == SC_OK, "inspect");
    sc_session_options_init(&options);
    options.runtime = &info;
    options.name = "ends";
    options.directory = run.c_str();
    options.profile = profile.c_str();
    options.owner = "host";
    options.flags = SC_SESSION_START;
    require(sc_session_open(&options, &session, &error) == SC_OK,
            std::string("start: ") + error.message);
  }
};
// What a call on another thread returned, and how long after |since| it did.
struct Waiting {
  std::thread thread;
  std::atomic<sc_status> status{SC_OK};
  std::atomic<Clock::rep> done{0};
  template <class Call>
  explicit Waiting(Call call) {
    thread = std::thread([this, call] {
      status = call();
      done = Clock::now().time_since_epoch().count();
    });
    std::this_thread::sleep_for(500ms);  // it is waiting by now
  }
  bool closed_within(std::chrono::milliseconds limit, Clock::time_point since) {
    thread.join();
    return status == SC_CLOSED && Clock::time_point(Clock::duration(done.load())) - since < limit;
  }
};
sc_view* frames_of(sc_session* session, int32_t page) {
  sc_surface_sink sink;
  sc_surface_sink_init(&sink);
  sc_view_options options;
  sc_view_options_init(&options);
  options.page = page;
  options.sink = &sink;
  sc_view* view = nullptr;
  sc_error error;
  require(sc_view_attach(session, &options, &view, &error) == SC_OK,
          std::string("attach: ") + error.message);
  return view;
}
// Waits up to 12 s a call for a frame, past those that arrive, to the status that ends them.
sc_status frames_end(sc_view* view) {
  for (;;) {
    sc_frame frame;
    sc_frame_init(&frame);
    sc_error error;
    const auto status = sc_view_next_frame(view, 12000, &frame, &error);
    if (status != SC_OK) return status;
    sc_frame_release(&frame);
  }
}

void closing() {
  Started started("closing");
  sc_error error;
  sc_session_options joined = started.options;
  joined.flags = 0;
  sc_session* second = nullptr;
  require(sc_session_open(&joined, &second, &error) == SC_OK, "a second handle joins");
  sc_event* event = nullptr;
  while (sc_session_next_event(second, 100, &event, &error) == SC_OK) sc_event_destroy(event);
#ifdef __APPLE__
  sc_tab tab;
  sc_tab_init(&tab);
  require(sc_tab_open(second, nullptr, 0, &tab, &error) == SC_OK, "open a tab");
  while (sc_session_next_event(second, 100, &event, &error) == SC_OK) sc_event_destroy(event);
  {
    sc_view* view = frames_of(second, tab.page);
    Waiting reader([&] { return frames_end(view); });
    const auto since = Clock::now();
    check(sc_view_detach(view, &error) == SC_OK, "detach under a reader");
    check(reader.closed_within(2s, since), "detaching ends a wait for a frame with SC_CLOSED");
    check(frames_end(view) == SC_CLOSED, "a detached view has no frames");
    sc_view_destroy(view);
  }
  sc_view* view = frames_of(second, tab.page);
  Waiting reader([&] { return frames_end(view); });
#endif
  Waiting events([&] {
    sc_event* got = nullptr;
    sc_error ignored;
    sc_status status;
    while ((status = sc_session_next_event(second, 12000, &got, &ignored)) == SC_OK)
      sc_event_destroy(got);
    return status;
  });
  const auto since = Clock::now();
  check(sc_session_close(second, 0, &error) == SC_OK && Clock::now() - since < 2s,
        "closing does not wait for a thread that is waiting for events");
  check(events.closed_within(2s, since), "closing ends a wait for events with SC_CLOSED");
#ifdef __APPLE__
  check(reader.closed_within(2s, since), "closing ends a wait for a frame with SC_CLOSED");
  sc_view_destroy(view);
#endif
  sc_session_destroy(second);
  check(sc_session_close(started.session, 1, &error) == SC_OK, "shut down");
  sc_session_destroy(started.session);
}

void engine_exit() {
  Started started("exit");
  sc_session* session = started.session;
  sc_error error;
  sc_tab tab;
  sc_tab_init(&tab);
  require(sc_tab_open(session, nullptr, 1, &tab, &error) == SC_OK, "open an agent tab");
  sc_event* event = nullptr;
  require(sc_session_next_event(session, 2000, &event, &error) == SC_OK, "first event");
  sc_event_destroy(event);
#ifdef __APPLE__
  sc_view* view = frames_of(session, tab.page);
  Waiting reader([&] { return frames_end(view); });
  const auto since = Clock::now();
#endif
  const char* arguments = "{\"expression\":\"exit\"}";
  sc_json* reply = nullptr;
  sc_agent_call(session, tab.page, "evaluate", arguments, std::strlen(arguments), 0, 3000, &reply,
                &error);
  if (reply) sc_json_destroy(reply);
  bool exited = false;
  const auto deadline = Clock::now() + 15s;
  while (!exited && Clock::now() < deadline) {
    const auto status = sc_session_next_event(session, 1000, &event, &error);
    if (status == SC_OK) {
      exited = sc_event_kind_of(event) == SC_EVENT_ENGINE_EXITED;
      sc_event_destroy(event);
    } else if (status != SC_TIMEOUT) {
      break;
    }
  }
  check(exited, "an engine that exits is an engine.exited event");
#ifdef __APPLE__
  check(reader.closed_within(5s, since), "an engine that exits ends a wait for a frame");
  sc_view_destroy(view);
#endif
  sc_session_close(session, 0, &error);
  sc_session_destroy(session);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: embed_test SERVICE FAKE_ENGINE\n";
    return 2;
  }
  service_binary = argv[1];
  engine_binary = argv[2];
  char pattern[] = "/tmp/sc-embed-XXXXXX";
  require(::mkdtemp(pattern) != nullptr, "temporary directory");
  root = pattern;
  try {
    check(sc_embed_abi_version() == SC_EMBED_ABI_VERSION && sc_abi_version() == SC_ABI_VERSION,
          "embed.h has its own ABI version and leaves client.h's alone");
    std::cerr << "-- runtime\n";
    runtime();
    std::cerr << "-- session_flow\n";
    session_flow();
    std::cerr << "-- devtools_session\n";
    devtools_session();
    std::cerr << "-- closing\n";
    closing();
    std::cerr << "-- engine_exit\n";
    engine_exit();
  } catch (const std::exception& error) {
    std::cerr << "ERROR: " << error.what() << " (after: " << last_check << ")\n";
    ++failures;
  }
  // Stop anything a failed check left running before removing its directory.
  for (const auto& [name, dir] : {std::pair{"embed", "run"}, std::pair{"raw", "devtools-run"},
                                  std::pair{"ends", "closing-run"}, std::pair{"ends", "exit-run"}})
    if (fs::exists(root / dir / (std::string(name) + ".sock")))
      run({service_binary, "--session", name, "--session-dir", (root / dir).string(), "close"});
  fs::remove_all(root);
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "embed_test: all checks passed\n";
  return 0;
}
