// SPDX-License-Identifier: MIT
#include "protocol.hpp"

#include "suitecut/agent_tools.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <set>
#include <vector>

#ifndef SUITECUT_SESSION_VERSION
#define SUITECUT_SESSION_VERSION "0.0.0"
#endif

namespace suitecut::session {
namespace {

int page_of(const Json& object, const char* key = "page") {
  if (!object.contains(key) || !object.at(key).is_integer())
    throw Refused(
        "invalid_request",
        std::string("A ") + (std::string(key) == "view" ? "view" : "page") + " ID is required");
  const auto page = object.at(key).as_int();
  if (page < 2 || page > INT_MAX)
    throw Refused(std::string(key) == "view" ? "unknown_view" : "unknown_page",
                  std::string(key) == "view" ? "No such view" : "No such tab");
  return static_cast<int>(page);
}

double number_in(const Json& object, const char* key, double low, double high) {
  if (!object.contains(key) || !object.at(key).is_number())
    throw Refused("invalid_input", std::string("Missing ") + key);
  const auto value = object.at(key).as_double();
  if (!(value >= low && value <= high))
    throw Refused("invalid_input", std::string("Out of range: ") + key);
  return value;
}

// The names in a comma-separated list of tool groups.
std::vector<std::string> group_names(const std::string& groups) {
  std::vector<std::string> out;
  for (std::size_t begin = 0; begin <= groups.size();) {
    const auto end = groups.find(',', begin);
    out.push_back(groups.substr(begin, end == std::string::npos ? std::string::npos : end - begin));
    if (end == std::string::npos) break;
    begin = end + 1;
  }
  return out;
}

std::string joined(const std::vector<std::string>& names) {
  std::string out;
  for (const auto& name : names) out += (out.empty() ? "" : ",") + name;
  return out.empty() ? "core" : out;
}

// What a grant for `requested` gives in a session started with `session`: the groups the
// session has, in the order asked. Core is in every session, and `all` asked of a session
// without it gives the session's groups, except devtools: raw protocol access is given
// only by a grant that names it.
std::string groups_within(const std::string& requested, const std::string& session) {
  const auto has = group_names(session);
  const bool every = std::ranges::find(has, "all") != has.end();
  std::vector<std::string> out;
  for (const auto& name : group_names(requested))
    if (every || name == "core" || std::ranges::find(has, name) != has.end())
      out.push_back(name);
    else if (name == "all")
      for (const auto& group : has)
        if (group != "devtools") out.push_back(group);
  return joined(out);
}

bool names_devtools(const std::string& groups) {
  const auto names = group_names(groups);
  return std::ranges::find(names, "devtools") != names.end();
}

// A set of tools without the ones that speak a raw protocol: any DevTools command
// (`devtools`), any engine command (`submit` with `result` and `cancel`, `command`, and
// `batch`, which runs commands), and any BiDi command. `all` holds them without naming
// the devtools group, so they are taken out by name.
std::set<std::string> without_raw(std::set<std::string> tools) {
  for (const char* raw : {"devtools", "submit", "result", "cancel", "command", "batch", "bidi"})
    tools.erase(raw);
  return tools;
}

// What an agent that joins with no grant gets: the session's groups without raw protocol
// access, which only a grant naming devtools gives. `all` holds it, so it is spelled out.
std::string groups_without_raw(const std::string& session) {
  std::vector<std::string> out;
  for (const auto& name : group_names(session))
    if (name == "all")
      out.insert(out.end(), {"core", "network", "state", "debug", "media"});
    else if (name != "devtools")
      out.push_back(name);
  return joined(out);
}

std::string text_in(const Json& object, const char* key, const std::string& fallback = "") {
  return object.contains(key) && object.at(key).is_string() ? object.at(key).as_string() : fallback;
}

// A view's scale: device pixels per CSS pixel, its window's backing scale.
// The rules a tabs.sleep brings (Host::Sleep); one left out is the engine's own.
Json sleep_rules(const Json& params) {
  Json rules = Json::object{};
  for (const auto* key : {"soundMs", "answerMs", "settleMs", "leaveMs", "wakeMs"}) {
    if (!params.contains(key)) continue;
    if (!params.at(key).is_integer() || params.at(key).as_int() < 0 ||
        params.at(key).as_int() > INT_MAX)
      throw Refused("invalid_request", std::string(key) + " is a number of milliseconds");
    rules[key] = params.at(key);
  }
  if (!params.contains("ignore")) return rules;
  const auto& ignore = params.at("ignore");
  bool known = ignore.is_array();
  if (known)
    for (const auto& name : ignore.as_array())
      known = known && (name == Json("changes") || name == Json("notifications") ||
                        name == Json("pdf") || name == Json("paused"));
  if (!known)
    throw Refused("invalid_request", "ignore lists changes, notifications, pdf or paused");
  rules["ignore"] = ignore;
  return rules;
}

std::optional<double> scale_in(const Json& params) {
  if (!params.contains("scale")) return std::nullopt;
  return number_in(params, "scale", 0.25, 8);
}

// What view.attach asks of its frames: `scale`, `fps` (1 to 240, its
// display's refresh rate) and `format` ("nv12", the default, or "bgra").
ViewOptions view_options(const Json& params) {
  ViewOptions view;
  view.scale = scale_in(params);
  if (params.contains("fps")) {
    if (!params.at("fps").is_integer())
      throw Refused("invalid_input", "fps is a whole number of frames per second");
    view.fps = static_cast<int>(number_in(params, "fps", 1, 240));
  }
  if (params.contains("format")) {
    view.format = text_in(params, "format");
    if (view.format != "nv12" && view.format != "bgra")
      throw Refused("unsupported", "A view's frames are nv12 or bgra");
  }
  if (params.contains("menus")) {
    if (!params.at("menus").is_bool()) throw Refused("invalid_input", "menus is true or false");
    view.menus = params.at("menus").as_bool();
  }
  return view;
}

// A remote-layer view's screenRect: the host view's rectangle in Cocoa's
// global screen points, {x, y, width, height}.
ScreenRect screen_rect_in(const Json& params) {
  if (!params.contains("screenRect") || !params.at("screenRect").is_object())
    throw Refused("invalid_input", "A remote-layer view has a screenRect {x, y, width, height}");
  const auto& rect = params.at("screenRect");
  return ScreenRect{number_in(rect, "x", -1e7, 1e7), number_in(rect, "y", -1e7, 1e7),
                    number_in(rect, "width", 1, 1e6), number_in(rect, "height", 1, 1e6)};
}

// view.screen: the engine's screen command, from {screen, available, position}, or from a null
// screen, which takes the host's display back.
Json screen_fields(const Json& params) {
  if (!params.contains("screen"))
    throw Refused("invalid_input", "view.screen has a screen {x, y, width, height}, or null");
  if (params.at("screen").is_null()) return Json(Json::object{});
  const auto whole = [](const Json& from, const char* key, double low) {
    return static_cast<int>(std::lround(number_in(from, key, low, INT_MAX)));
  };
  Json fields(Json::object{});
  for (const auto* key : {"screen", "available"}) {
    if (!params.contains(key)) continue;
    const auto& rect = params.at(key);
    if (!rect.is_object())
      throw Refused("invalid_input", std::string(key) + " is {x, y, width, height}");
    fields[key] = Json{{"x", whole(rect, "x", -INT_MAX)},
                       {"y", whole(rect, "y", -INT_MAX)},
                       {"width", whole(rect, "width", 1)},
                       {"height", whole(rect, "height", 1)}};
  }
  if (params.contains("position")) {
    const auto& at = params.at("position");
    if (!at.is_object()) throw Refused("invalid_input", "position is {x, y}");
    fields["position"] = Json{{"x", whole(at, "x", -INT_MAX)}, {"y", whole(at, "y", -INT_MAX)}};
  }
  return fields;
}

// A view.attach sink: "remote-layer" (or {kind: "remote-layer"}), or a
// mach-bootstrap object. Returns the kind.
std::string sink_kind(const Json& sink) {
  if (sink.is_string()) return sink.as_string();
  if (sink.is_object()) return text_in(sink, "kind");
  return "";
}

Json layer_json(const LayerView& view) {
  return Json{{"width", view.width}, {"height", view.height}, {"scale", view.scale}};
}

// The engine command for a person's history step: the engine names each by
// the page API call it is.
Json history_fields(const std::string& history) {
  if (history == "back") return Json{{"command", "historyBack"}, {"api", "page.goBack"}};
  if (history == "forward") return Json{{"command", "historyForward"}, {"api", "page.goForward"}};
  if (history == "reload") return Json{{"command", "reload"}, {"api", "page.reload"}};
  throw Refused("invalid_request", "Navigate to a URL, or back, forward or reload");
}

Json mouse_button(const Json& event, Json fields) {
  const auto button = text_in(event, "button", "left");
  if (button != "left" && button != "right" && button != "middle")
    throw Refused("invalid_input", "Unknown button");
  fields["button"] = button;
  fields["clickCount"] = static_cast<int>(number_in(event, "clickCount", 1, INT_MAX));
  return fields;
}

// Protocol 0's input: the engine's input command from a viewer's event,
// field by field, and whether it is the kind of input that takes the tab: a
// press, a key or typed text. Moving the pointer or scrolling doesn't.
std::pair<Json, bool> input_fields0(const Json& event) {
  const auto kind = text_in(event, "kind");
  const auto action = text_in(event, "action");
  if (kind == "mouse") {
    Json fields{{"command", "input"}, {"kind", "mouse"}, {"action", action}};
    if (action == "move") {
      fields["x"] = number_in(event, "x", -INT_MAX, INT_MAX);
      fields["y"] = number_in(event, "y", -INT_MAX, INT_MAX);
      fields["steps"] = 1;
      return {fields, false};
    }
    if (action == "down" || action == "up") {
      return {mouse_button(event, fields), action == "down"};
    }
    if (action == "wheel") {
      fields["deltaX"] = number_in(event, "deltaX", -INT_MAX, INT_MAX);
      fields["deltaY"] = number_in(event, "deltaY", -INT_MAX, INT_MAX);
      return {fields, false};
    }
    throw Refused("invalid_input", "Unknown mouse action");
  }
  if (kind == "keyboard") {
    if (action == "down" || action == "up") {
      if (!event.contains("key") || !event.at("key").is_string() ||
          event.at("key").as_string().empty())
        throw Refused("invalid_input", "A key names its key");
      return {Json{{"command", "input"},
                   {"kind", "keyboard"},
                   {"action", action},
                   {"key", event.at("key")}},
              action == "down"};
    }
    if (action == "insertText") {
      if (!event.contains("text") || !event.at("text").is_string())
        throw Refused("invalid_input", "Typed text is a string");
      return {Json{{"command", "input"},
                   {"kind", "keyboard"},
                   {"action", "insertText"},
                   {"text", event.at("text")}},
              true};
    }
    throw Refused("invalid_input", "Unknown keyboard action");
  }
  throw Refused("invalid_input", "Input is mouse or keyboard");
}

std::string decode_base64(const std::string& text) {
  auto value = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  int bits = 0, buffer = 0;
  for (const char c : text) {
    if (c == '=') break;
    const int v = value(c);
    if (v < 0) throw Refused("failed", "The engine returned a screenshot that is not base64");
    buffer = (buffer << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> bits) & 0xff));
    }
  }
  return out;
}

// What a protocol 1 connection is bound to by its hello.
enum class Role { host, agent };
struct Connection {
  int protocol = -1;  // -1 until its first message
  bool greeted = false;
  std::string owner;
  Role role = Role::host;
  std::string groups;
  std::set<std::string> tools;
  std::optional<std::string> grant;
  std::optional<std::size_t> max_bytes;
  bool prompts = false;  // it answers its owner's dialogs
  // Input sent to the engine and not yet answered, oldest first: the
  // engine runs a queue per device, so this connection's own order holds
  // while it streams one device's events.
  struct Inflight {
    std::string device, op;
    int view = 0;
    bool notify = false;  // no reply: a failure becomes an input.failed event
    suitecut::Request request;
  };
  std::deque<Inflight> inflight;
};

Connection& connection_of(control::Peer& peer) {
  if (!peer.state) peer.state = std::make_shared<Connection>();
  return *std::static_pointer_cast<Connection>(peer.state);
}

Json error0(const std::string& code, const std::string& message) {
  return Json{{"ok", false}, {"error", Json{{"code", code}, {"message", message}}}};
}

Json reply1(const Json& id, Json result) {
  return Json{{"v", 1}, {"id", id}, {"ok", true}, {"result", std::move(result)}};
}
Json error1(const Json& id, const std::string& code, const std::string& message) {
  return Json{{"v", 1},
              {"id", id},
              {"ok", false},
              {"error", Json{{"code", code}, {"message", message}, {"retryable", code == "busy"}}}};
}

// The storage a request names: `profile` is "default", a saved profile's
// name, or "incognito" (also `incognito: true`). Neither field: none.
std::optional<Storage> storage_in(const Json& params) {
  const bool incognito_flag = params.contains("incognito");
  if (incognito_flag && !params.at("incognito").is_bool())
    throw Refused("invalid_request", "incognito is true or false");
  const bool incognito = incognito_flag && params.at("incognito").as_bool();
  if (!params.contains("profile")) {
    if (incognito) return Storage{Storage::Kind::incognito, ""};
    return incognito_flag ? std::optional<Storage>(Storage{}) : std::nullopt;
  }
  if (!params.at("profile").is_string())
    throw Refused("invalid_profile", "profile is a saved profile's name, default or incognito");
  const auto name = params.at("profile").as_string();
  Storage storage;
  if (name == "incognito")
    storage.kind = Storage::Kind::incognito;
  else if (name != "default") {
    if (!saved_profile_name(name))
      throw Refused("invalid_profile",
                    "A saved profile's name is 1 to 64 of [A-Za-z0-9_-], not default or incognito");
    storage = Storage{Storage::Kind::saved, name};
  }
  if (incognito_flag && incognito != (storage.kind == Storage::Kind::incognito))
    throw Refused("invalid_profile", "profile and incognito disagree");
  return storage;
}

void host_only(const Connection& connection, const std::string& op) {
  if (connection.role != Role::host) throw Refused("forbidden", "An agent may not use " + op);
}

// One engine command of a person's input. Pointer and wheel go to the
// engine's mouse queue, keys and text to its keyboard queue.
struct InputStep {
  std::string device;
  Json fields;
  bool takes = false;
};

// The engine commands for one input op. A pointer action at a position
// moves there first; moving never takes the tab. Pointer and wheel go
// through CEF's own input path: no DevTools round trip in the engine.
std::vector<InputStep> input_steps(const std::string& op, const Json& params) {
  std::vector<InputStep> steps;
  auto mouse = [](Json fields) {
    fields["command"] = "input";
    fields["kind"] = "mouse";
    fields["backend"] = "cef";
    return fields;
  };

  // The modifier keys the host says are held, by their DOM key names, as
  // DevTools' bits; the engine then lets go of any it thought held.
  auto with_modifiers = [&](Json fields) {
    if (!params.contains("modifiers")) return fields;
    if (!params.at("modifiers").is_array())
      throw Refused("invalid_input", "modifiers lists Shift, Control, Alt and Meta");
    std::int64_t bits = 0;
    for (const auto& name : params.at("modifiers").as_array()) {
      const auto key = name.is_string() ? name.as_string() : std::string();
      const std::int64_t bit = key == "Alt"       ? 1
                               : key == "Control" ? 2
                               : key == "Meta"    ? 4
                               : key == "Shift"   ? 8
                                                  : 0;
      if (!bit) throw Refused("invalid_input", "modifiers lists Shift, Control, Alt and Meta");
      bits |= bit;
    }
    fields["modifiers"] = bits;
    return fields;
  };
  auto move_to = [&] {
    if (!params.contains("x") && !params.contains("y")) return;
    steps.push_back({"mouse",
                     with_modifiers(mouse(Json{{"action", "move"},
                                               {"x", number_in(params, "x", -INT_MAX, INT_MAX)},
                                               {"y", number_in(params, "y", -INT_MAX, INT_MAX)},
                                               {"steps", 1}})),
                     false});
  };
  const auto action = text_in(params, "action");
  if (op == "input.pointer") {
    if (action == "leave") {
      // The pointer left the view: hover ends where it last was.
      steps.push_back({"mouse", with_modifiers(mouse(Json{{"action", "leave"}})), false});
    } else if (action == "move") {
      if (!params.contains("x") || !params.contains("y"))
        throw Refused("invalid_input", "A move has x and y");
      move_to();
    } else if (action == "down" || action == "up") {
      Json button = params;
      if (!button.contains("clickCount")) button["clickCount"] = 1;
      auto fields = with_modifiers(mouse_button(button, mouse(Json{{"action", action}})));
      move_to();
      steps.push_back({"mouse", std::move(fields), action == "down"});
    } else {
      throw Refused("invalid_input", "A pointer action is move, down, up or leave");
    }
  } else if (op == "input.wheel") {
    Json fields = mouse(Json{{"action", "wheel"},
                             {"deltaX", number_in(params, "deltaX", -INT_MAX, INT_MAX)},
                             {"deltaY", number_in(params, "deltaY", -INT_MAX, INT_MAX)}});
    // A trackpad's pixel deltas and where in its gesture they are.
    if (params.contains("precise")) {
      if (!params.at("precise").is_bool()) throw Refused("invalid_input", "precise is a boolean");
      fields["precise"] = params.at("precise");
    }
    static const std::set<std::string> phases{"mayBegin", "began", "changed", "ended", "cancelled"},
        momenta{"began", "changed", "ended"};
    if (params.contains("phase")) {
      if (!phases.contains(text_in(params, "phase")))
        throw Refused("invalid_input",
                      "A wheel phase is mayBegin, began, changed, ended or cancelled");
      fields["phase"] = params.at("phase");
    }
    if (params.contains("momentum")) {
      if (!momenta.contains(text_in(params, "momentum")))
        throw Refused("invalid_input", "A wheel momentum is began, changed or ended");
      fields["momentum"] = params.at("momentum");
    }
    move_to();
    steps.push_back({"mouse", with_modifiers(std::move(fields)), false});
  } else if (op == "input.key") {
    if (action != "down" && action != "up")
      throw Refused("invalid_input", "A key action is down or up");
    if (text_in(params, "key").empty()) throw Refused("invalid_input", "A key names its key");
    // backend cef: a windowed (remote-layer) page takes a viewer's keys as
    // native events; an offscreen page as before.
    steps.push_back({"keyboard",
                     Json{{"command", "input"},
                          {"kind", "keyboard"},
                          {"action", action},
                          {"backend", "cef"},
                          {"key", params.at("key")}},
                     action == "down"});
  } else if (op == "input.text") {
    if (!params.contains("text") || !params.at("text").is_string())
      throw Refused("invalid_input", "Typed text is a string");
    steps.push_back({"keyboard",
                     Json{{"command", "input"},
                          {"kind", "keyboard"},
                          {"action", "insertText"},
                          {"backend", "cef"},
                          {"text", params.at("text")}},
                     true});
  } else {
    throw Refused("invalid_input",
                  "An input event is input.pointer, input.wheel, input.key or "
                  "input.text");
  }
  return steps;
}

bool streamed_input(const std::string& op) {
  return op == "input.pointer" || op == "input.wheel" || op == "input.key" || op == "input.text" ||
         op == "input.batch";
}

// Waits for this connection's input until at most |keep| is unanswered. A
// notification's failure becomes an input.failed event; a request's is
// kept in |failure| for its reply.
void settle(Host& host, Connection& connection, std::size_t keep = 0,
            std::string* failure = nullptr) {
  while (connection.inflight.size() > keep) {
    auto item = std::move(connection.inflight.front());
    connection.inflight.pop_front();
    try {
      Host::Settle(item.request);
    } catch (const std::exception& error) {
      if (!item.notify) {
        if (failure && failure->empty()) *failure = error.what();
        continue;
      }
      try {
        host.Notify(connection.owner, Json{{"type", "input.failed"},
                                           {"view", item.view},
                                           {"op", item.op},
                                           {"message", error.what()}});
      } catch (...) {
      }
    }
  }
}

// What the engine has already answered, without waiting.
void collect(Host& host, Connection& connection) {
  std::size_t ready = 0;
  for (auto& item : connection.inflight) {
    if (item.request.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) break;
    ++ready;
  }
  settle(host, connection, connection.inflight.size() - ready);
}

void submit(Host& host, Connection& connection, int view, const std::string& op, InputStep step,
            bool notify) {
  // The engine keeps each device's order; between devices, wait for the
  // other device's events first. Hold at most 256 unanswered.
  if (!connection.inflight.empty() && connection.inflight.back().device != step.device)
    settle(host, connection);
  if (connection.inflight.size() >= 256) settle(host, connection, 128);
  connection.inflight.push_back(
      {step.device, op, view, notify,
       host.SubmitInput(connection.owner, view, std::move(step.fields), step.takes)});
}

// Protocol 0 replies keep the tab fields they always had.
void strip_tab0(Json& tab) {
  if (!tab.is_object()) return;
  for (const auto* key :
       {"opener", "popup", "loading", "canGoBack", "canGoForward", "profile", "crashed",
        "loadError", "audible", "capturing", "edited", "sleeping", "muted"})
    tab.as_object().erase(key);
}
Json strip0(Json result) {
  if (result.is_object() && result.contains("tabs") && result.at("tabs").is_array()) {
    for (auto& tab : result["tabs"].as_array()) strip_tab0(tab);
  } else if (result.is_object() && result.contains("page") && result.contains("control")) {
    strip_tab0(result);
  }
  return result;
}

// An IME range: [start, end] in UTF-16 code units.
Json ime_range(const Json& params, const char* key) {
  const auto& range = params.at(key);
  if (!range.is_array() || range.as_array().size() != 2 || !range.as_array()[0].is_integer() ||
      !range.as_array()[1].is_integer() || range.as_array()[0].as_int() < 0 ||
      range.as_array()[1].as_int() < range.as_array()[0].as_int())
    throw Refused("invalid_input", std::string(key) + " is [start, end] with 0 <= start <= end");
  return range;
}

}  // namespace

Json Protocols::Handle(control::Peer& peer, const Json& message) {
  auto& connection = connection_of(peer);
  if (connection.protocol < 0) {
    connection.protocol =
        options_.protocol1 && message.is_object() && message.contains("v") ? 1 : 0;
    // On protocol 1, session.close is for hosts: a protocol 0 close
    // envelope on the same connection must not get round that.
    if (connection.protocol == 1) peer.session_requests = false;
  }
  if (connection.protocol == 1) return Protocol1(peer, message);
  if (!options_.protocol0)
    return error0("protocol_unsupported", "This session speaks protocol 1 only; begin with hello");
  return Protocol0(message);
}

void Protocols::Closed(control::Peer& peer) { host_.ReaderGone(peer.id); }

// ---- Protocol 0 ---------------------------------------------------------

Json Protocols::Protocol0(const Json& envelope) {
  try {
    host_.Live();
    if (!envelope.is_object() || !envelope.contains("owner") || !envelope.at("owner").is_string() ||
        !safe_token(envelope.at("owner").as_string(), 0))
      throw Refused("invalid_owner", "Every request names its owner");
    const auto& owner = envelope.at("owner").as_string();
    Json result;
    if (envelope.contains("request")) {
      const auto& request = envelope.at("request");
      if (!request.is_object() || !request.contains("tool") || !request.at("tool").is_string())
        throw Refused("invalid_request", "A tool call names its tool");
      const auto tool = request.at("tool").as_string();
      if (!host_.Tools().contains(tool))
        throw Refused("unknown_tool", "Not a shared browser tool: " + tool);
      const int page = page_of(envelope);
      const Json arguments =
          request.contains("arguments") ? request.at("arguments") : Json(Json::object{});
      if (!arguments.is_object()) throw Refused("invalid_request", "Tool arguments are an object");
      // Protocol 0 has no roles and no grants, so it stops short of the raw protocol group: a
      // session that has devtools gives it to protocol 1 hosts and to agents a host granted it.
      const auto reach = without_raw(host_.Tools());
      if (!reach.contains(tool))
        throw Refused("forbidden", "Protocol 0 has no raw protocol tools; use protocol 1: " + tool);
      result = host_.Agent(owner, page, tool, arguments, Claim::after, std::nullopt, &reach).result;
    } else if (envelope.contains("tabs"))
      result = strip0(Tabs0(owner, envelope.at("tabs")));
    else if (envelope.contains("view"))
      result = View0(owner, envelope.at("view"));
    else if (envelope.contains("watch")) {
      const auto& watch = envelope.at("watch");
      const auto cursor =
          watch.is_object() && watch.contains("cursor") && watch.at("cursor").is_integer()
              ? static_cast<std::uint64_t>(std::max<std::int64_t>(0, watch.at("cursor").as_int()))
              : 0;
      const auto timeout =
          watch.is_object() && watch.contains("timeoutMs") && watch.at("timeoutMs").is_integer()
              ? std::clamp<std::int64_t>(watch.at("timeoutMs").as_int(), 0, 25000)
              : 20000;
      result = strip0(host_.Watch(owner, cursor, std::chrono::milliseconds(timeout)));
    } else if (envelope.contains("catalog"))
      result = host_.Catalog(without_raw(host_.Tools()));
    else
      throw Refused("invalid_request", "Unknown shared session request");
    return Json{{"ok", true}, {"result", std::move(result)}};
  } catch (const Refused& refused) {
    return error0(refused.code, refused.what());
  } catch (const std::exception& error) {
    return error0("failed", error.what());
  }
}

Json Protocols::Tabs0(const std::string& owner, const Json& tabs) {
  if (!tabs.is_object() || !tabs.contains("op") || !tabs.at("op").is_string())
    throw Refused("invalid_request", "A tabs request names its op");
  const auto op = tabs.at("op").as_string();
  if (op == "list") return host_.List(owner);
  if (op == "open") {
    // A `by` that is not a string reads as the default, as it always has.
    const auto by = text_in(tabs, "by", "agent");
    if (by != "agent" && by != "human")
      throw Refused("invalid_request", "A tab opens for an agent or a person");
    std::optional<std::string> url;
    if (tabs.contains("url")) url = host_.CheckedUrl(tabs.at("url"));
    return host_.Open(owner, by == "agent" ? Control::agent : Control::unclaimed, url);
  }
  const int page = page_of(tabs);
  if (op == "close") {
    host_.CloseTab(owner, page);
    return Json{{"closed", true}};
  }
  if (op == "navigate") {
    // A person's navigation from the app's toolbar.
    Json fields = tabs.contains("url")
                      ? Json{{"command", "navigate"}, {"url", host_.CheckedUrl(tabs.at("url"))}}
                      : history_fields(text_in(tabs, "history"));
    return host_.Navigate(owner, page, std::move(fields));
  }
  if (op == "take") return host_.Take(owner, page);
  if (op == "release") return host_.Release(owner, page, Control::human);
  throw Refused("invalid_request", "Unknown tabs op: " + op);
}

Json Protocols::View0(const std::string& owner, const Json& view) {
  if (!view.is_object() || !view.contains("op") || !view.at("op").is_string())
    throw Refused("invalid_request", "A view request names its op");
  const auto op = view.at("op").as_string();
  const int page = page_of(view);
  host_.TabOf(owner, page);
  if (op == "attach") {
    // macOS bootstrap service names are at most 128 bytes (BOOTSTRAP_MAX_NAME_LEN).
    if (!view.contains("port") || !view.at("port").is_string() ||
        !safe_token(view.at("port").as_string(), 128))
      throw Refused("invalid_request", "Attach names the receiver's Mach port");
    // Protocol 0 moves the page's one output to the newest attach.
    return Json{
        {"enginePid", host_.Attach(owner, page, view.at("port").as_string(), true, false).pid}};
  }
  if (op == "detach") {
    host_.Detach(owner, page);
    return Json{{"detached", true}};
  }
  if (op == "screenshot") return host_.Screenshot(owner, page);
  if (op == "resize") {
    const int width = static_cast<int>(number_in(view, "width", 1, INT_MAX));
    const int height = static_cast<int>(number_in(view, "height", 1, INT_MAX));
    host_.Resize(owner, page, width, height);
    return Json{{"width", width}, {"height", height}};
  }
  if (op == "input") {
    if (!view.contains("event") || !view.at("event").is_object())
      throw Refused("invalid_input", "Input carries an event");
    auto [fields, takes] = input_fields0(view.at("event"));
    host_.Input(owner, page, std::move(fields), takes);
    return Json{{"delivered", true}};
  }
  throw Refused("invalid_request", "Unknown view op: " + op);
}

// ---- Protocol 1 ---------------------------------------------------------

Json Protocols::Protocol1(control::Peer& peer, const Json& message) {
  auto& connection = connection_of(peer);
  Json id;
  try {
    if (!message.is_object() || !message.contains("v"))
      throw Refused("invalid_request",
                    "This connection speaks protocol 1: every message carries \"v\":1");
    if (message.contains("id") && message.at("id").is_integer()) id = message.at("id");
    if (!message.at("v").is_integer() || message.at("v").as_int() != 1)
      throw Refused("protocol_unsupported", "This session speaks protocol 1");
    // Input may come as a notification, with no id: it streams to the
    // engine and gets no reply. A failure comes as an input.failed event.
    if (!message.contains("id") && connection.greeted && message.contains("op") &&
        message.at("op").is_string() && streamed_input(message.at("op").as_string()) &&
        message.at("op") != Json("input.batch")) {
      const auto op = message.at("op").as_string();
      const Json params = message.contains("params") ? message.at("params") : Json(Json::object{});
      int view = 0;
      try {
        if (connection.role != Role::host || connection.grant)
          throw Refused("forbidden", op + " is for a host");
        if (!params.is_object()) throw Refused("invalid_request", "params is an object");
        view = page_of(params, "view");
        if (connection.grant && !host_.GrantFor(*connection.grant))
          throw Refused("not_granted", "This connection's grant was revoked or has expired");
        host_.Live();
        for (auto& step : input_steps(op, params))
          submit(host_, connection, view, op, std::move(step), true);
        collect(host_, connection);
      } catch (const std::exception& error) {
        const auto* refused = dynamic_cast<const Refused*>(&error);
        try {
          host_.Notify(connection.owner, Json{{"type", "input.failed"},
                                              {"view", view},
                                              {"op", op},
                                              {"code", refused ? refused->code : "failed"},
                                              {"message", error.what()}});
        } catch (...) {
        }
      }
      return Json{};
    }
    if (!message.contains("id") || !message.at("id").is_integer())
      throw Refused("invalid_request", "A request carries an integer id");
    if (!message.contains("op") || !message.at("op").is_string())
      throw Refused("invalid_request", "A request names its op");
    const auto op = message.at("op").as_string();
    const Json params = message.contains("params") ? message.at("params") : Json(Json::object{});
    if (!params.is_object()) throw Refused("invalid_request", "params is an object");

    Json result;
    if (op == "hello") {
      if (connection.greeted)
        throw Refused("invalid_request", "This connection has already said hello");
      bool speaks = false;
      if (params.contains("protocols") && params.at("protocols").is_array())
        for (const auto& version : params.at("protocols").as_array())
          speaks = speaks || (version.is_integer() && version.as_int() == 1);
      if (!speaks)
        throw Refused("protocol_unsupported", "This session speaks protocols 0 and 1; offer 1");
      if (!params.contains("owner") || !params.at("owner").is_string() ||
          !safe_token(params.at("owner").as_string(), 0))
        throw Refused("invalid_owner", "hello names its owner: [A-Za-z0-9._:-]");
      const auto owner = params.at("owner").as_string();
      const auto role = text_in(params, "role", "host");
      if (role != "host" && role != "agent")
        throw Refused("invalid_request", "The role is host or agent");
      Connection bound;
      bound.owner = owner;
      bound.role = role == "agent" ? Role::agent : Role::host;
      bound.groups = host_.ToolGroups();
      if (params.contains("grant") && params.at("grant").is_string()) {
        const auto token = params.at("grant").as_string();
        const auto grant = host_.GrantFor(token);
        if (!grant || grant->owner != owner)
          throw Refused("not_granted", "The grant is missing, expired or for another owner");
        bound.role = Role::agent;
        bound.groups = grant->groups;
        bound.grant = token;
      } else if (bound.role == Role::agent) {
        // Hosts are the same user's apps; it is agents that need a host's grant.
        if (options_.grants_required)
          throw Refused("not_granted", "An agent in this session needs a grant from its host");
      }
      bound.tools = host_.ToolsIn(bound.groups);
      // An agent has raw protocol tools only from a grant that names devtools. One that
      // joined without a grant has the session's other tools, and is told the groups so.
      if (bound.role == Role::agent && !(bound.grant && names_devtools(bound.groups)))
        bound.tools = without_raw(std::move(bound.tools));
      if (bound.role == Role::agent && !bound.grant)
        bound.groups = groups_without_raw(bound.groups);
      // Where the owner's tabs keep their data. A granted agent can't choose:
      // it uses the profile its owner's host chose.
      std::optional<Storage> storage;
      if (params.contains("profile") || params.contains("incognito")) {
        if (bound.grant)
          throw Refused("forbidden", "A granted agent uses the profile its host chose");
        storage = storage_in(params);
      }
      if (params.contains("accept") && params.at("accept").is_object() &&
          params.at("accept").contains("maxMessageBytes")) {
        const auto& limit = params.at("accept").at("maxMessageBytes");
        if (!limit.is_integer() || limit.as_int() < 1)
          throw Refused("invalid_request", "maxMessageBytes is a positive integer");
        bound.max_bytes = static_cast<std::size_t>(limit.as_int());
      }
      // What the client can do: a connection that lists "prompts" answers
      // the dialogs on its owner's pages (a host by asking the person, an
      // agent on the tabs it holds). While none is connected, the engine
      // answers them by default, as before.
      if (params.contains("capabilities")) {
        if (!params.at("capabilities").is_array())
          throw Refused("invalid_request", "capabilities lists strings");
        for (const auto& capability : params.at("capabilities").as_array()) {
          if (!capability.is_string())
            throw Refused("invalid_request", "capabilities lists strings");
          if (capability.as_string() == "prompts") bound.prompts = true;
        }
      }
      host_.BindStorage(owner, storage);
      bound.protocol = 1;
      bound.greeted = true;
      Json::array capabilities{"tabs",   "views",      "input.pointer", "input.key", "input.text",
                               "events", "agent.call", "grants",        "tabs.share"};
#ifdef __APPLE__
      capabilities.insert(capabilities.begin() + 2, Json("view.sink.mach-bootstrap"));
      // view.attach's scale, fps and format:"bgra", and view.resize's scale.
      for (const auto* name : {"view.scale", "view.fps", "view.format.bgra"})
        capabilities.push_back(name);
#endif
      capabilities.push_back("prompts");
      // Input as notifications and batches, wheel phases, page zoom.
      // input.pointer.leave and input.modifiers: a pointer leaving the view,
      // and the modifier keys held, on pointer and wheel events.
      for (const auto* name : {"input.notify", "input.batch", "input.wheel.phase", "view.zoom",
                               "input.pointer.leave", "input.modifiers"})
        capabilities.push_back(name);
      if (host_.Code()) capabilities.push_back("agent.code");
      // Remote-layer views: only a host attaches one, so only a host hears of it.
      if (host_.LayerViews() && role != "agent" && !bound.grant)
        capabilities.push_back("view.remoteLayer");
      if (host_.HostEvents())
        // crash: a tab's `crashed` field, `page_crashed`, and tabs.navigate
        // recovering a crashed tab.
        for (const auto* name :
             {"tabs.stop", "tab.loading", "tab.title", "view.cursor", "input.ime", "input.edit",
              "prompts.person", "find", "view.menus", "crash"})
          capabilities.push_back(name);
      // A tab's `loadError` field, from an engine that reports failed loads.
      if (host_.LoadErrors()) capabilities.push_back("loadError");
      // tabs.certificate and tab.certificate, and certificate.accept.
      if (host_.Certificates())
        for (const auto* name : {"tab.certificate", "certificate.accept"})
          capabilities.push_back(name);
      // tabs.sleep, and a tab's audible, capturing, edited and sleeping.
      if (host_.Sleeps()) capabilities.push_back("tabs.sleep");
      // tabs.mute, and a tab's muted.
      if (host_.Mutes()) capabilities.push_back("tabs.mute");
      // The display a view is on, and a popup's own fields.
      if (host_.Screens())
        for (const auto* name : {"view.screen", "tab.popup"}) capabilities.push_back(name);
      Json::array groups;
      for (const auto& name : group_names(bound.groups)) groups.push_back(name);
      Json engine = Json::object{};
      if (const auto pid = host_.EnginePid()) engine["pid"] = *pid;
      result =
          Json{{"protocol", 1},
               {"service", Json{{"name", service_name}, {"version", SUITECUT_SESSION_VERSION}}},
               {"runtime", Json{{"cef", host_.EngineVersion()}}},
               {"session", options_.session},
               {"owner", owner},
               {"profile", host_.StorageOf(owner).Wire()},
               {"role", role == "agent" || bound.grant ? "agent" : "host"},
               {"tools", std::move(groups)},
               {"engine", std::move(engine)},
               {"capabilities", std::move(capabilities)}};
      // Where an agent's files go: a relative path in a tool call is taken there.
      if (bound.role == Role::agent && host_.Files()) result["files"] = host_.Files()->path();
      const bool prompts = bound.prompts;
      connection = std::move(bound);
      // A person's prompts (files, permissions, logins, certificates,
      // downloads) are held only for a host, which can ask the person.
      if (prompts) host_.PromptHost(peer.id, owner, connection.role == Role::host);
      if (connection.role == Role::host) host_.HostOpened(peer.id, owner);
      return reply1(id, std::move(result));
    }
    if (!connection.greeted)
      throw Refused("hello_required", "A protocol 1 connection begins with hello");
    if (connection.grant && !host_.GrantFor(*connection.grant))
      throw Refused("not_granted", "This connection's grant was revoked or has expired");
    const auto& owner = connection.owner;
    // Events still read once the engine has gone, so readers get engine.exited.
    if (op != "events.next" && op != "session.status") host_.Live();
    // A request sees the input this connection streamed before it.
    if (!streamed_input(op)) settle(host_, connection);

    if (op == "session.status") {
      Json::array protocols;
      if (options_.protocol0) protocols.push_back(0);
      protocols.push_back(1);
      result = Json{{"pid", static_cast<std::int64_t>(::getpid())},
                    {"session", options_.session},
                    {"idleTimeoutMs", options_.idle_ms},
                    {"protocols", std::move(protocols)}};
    } else if (op == "session.close") {
      host_only(connection, op);
      peer.close_session = true;
      result = Json{{"closed", true}};
    } else if (op == "session.grant") {
      host_only(connection, op);
      if (params.contains("owner") && params.at("owner") != Json(owner))
        throw Refused("forbidden", "A host grants only its own owner");
      if (text_in(params, "role", "agent") != "agent")
        throw Refused("invalid_request", "A grant is for an agent");
      Host::Grant grant;
      grant.owner = owner;
      if (params.contains("tools")) {
        if (!params.at("tools").is_array() || params.at("tools").as_array().empty())
          throw Refused("invalid_request", "tools lists tool groups");
        for (const auto& group : params.at("tools").as_array()) {
          if (!group.is_string()) throw Refused("invalid_request", "tools lists tool groups");
          grant.groups += (grant.groups.empty() ? "" : ",") + group.as_string();
        }
        try {
          (void)agent_tool_catalog(grant.groups);
        } catch (const std::exception& error) {
          throw Refused("invalid_request", error.what());
        }
        // The reply's `tools` is what the agent will have, not what was asked.
        grant.groups = groups_within(grant.groups, host_.ToolGroups());
      } else {
        grant.groups = "core";
      }
      if (params.contains("ttlMs")) {
        if (!params.at("ttlMs").is_integer() || params.at("ttlMs").as_int() < 1)
          throw Refused("invalid_request", "ttlMs is a positive integer");
        grant.expires = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(params.at("ttlMs").as_int());
      }
      const auto groups = grant.groups;
      result = Json{{"grant", host_.AddGrant(std::move(grant))},
                    {"owner", owner},
                    {"role", "agent"},
                    {"tools", groups}};
    } else if (op == "session.revoke") {
      host_only(connection, op);
      if (!params.contains("grant") || !params.at("grant").is_string())
        throw Refused("invalid_request", "Name the grant");
      if (!host_.Revoke(owner, params.at("grant").as_string()))
        throw Refused("not_granted", "No such grant for this owner");
      result = Json{{"revoked", true}};
    } else if (op == "cookies.import") {
      // A person bringing logins over from another browser. Never an agent:
      // it would plant sessions in a profile other owners share.
      host_only(connection, op);
      if (!params.contains("cookies")) throw Refused("invalid_request", "Name the cookies");
      const auto storage = storage_in(params);
      if (!storage) throw Refused("invalid_request", "Name the profile to import into");
      result = host_.ImportCookies(*storage, params.at("cookies"));
    } else if (op == "tabs.list") {
      result = host_.List(owner, true);
    } else if (op == "tabs.open") {
      auto control = connection.role == Role::host ? Control::unclaimed : Control::agent;
      if (params.contains("by")) {
        const auto by = text_in(params, "by");
        if (by != "agent" && by != "human")
          throw Refused("invalid_request", "A tab opens for an agent or a person");
        if (by == "human" && connection.role != Role::host)
          throw Refused("forbidden", "An agent opens tabs as an agent");
        control = by == "agent" ? Control::agent : Control::unclaimed;
      }
      std::optional<std::string> url;
      if (params.contains("url")) url = host_.CheckedUrl(params.at("url"));
      // A tab a person views through a remote layer is a windowed page from
      // the start: CEF fixes windowed or offscreen when it makes the browser.
      bool layer = false;
      if (params.contains("sink")) {
        host_only(connection, "tabs.open with a sink");
        if (params.at("sink") != Json("remote-layer"))
          throw Refused("unsupported", "A tab's sink is remote-layer");
        if (!host_.LayerViews())
          throw Refused("unsupported", "This session's engine has no remote-layer views");
        layer = true;
      }
      result = host_.Open(owner, control, url, layer);
    } else if (op == "tabs.close") {
      const int page = page_of(params);
      if (connection.role != Role::host && host_.TabOf(owner, page).control != Control::agent)
        throw Refused("forbidden", "An agent closes only tabs it controls");
      host_.CloseTab(owner, page);
      result = Json{{"closed", true}};
    } else if (op == "tabs.navigate") {
      host_only(connection, op);
      const int page = page_of(params);
      Json fields = params.contains("url")
                        ? Json{{"command", "navigate"}, {"url", host_.CheckedUrl(params.at("url"))}}
                        : history_fields(text_in(params, "history"));
      result = host_.Navigate(owner, page, std::move(fields));
    } else if (op == "tabs.sleep") {
      host_only(connection, op);
      result = host_.Sleep(owner, page_of(params), sleep_rules(params));
    } else if (op == "tabs.mute") {
      host_only(connection, op);
      if (!params.contains("muted") || !params.at("muted").is_bool())
        throw Refused("invalid_request", "tabs.mute says muted: true or false");
      result = host_.Mute(owner, page_of(params), params.at("muted").as_bool());
    } else if (op == "tabs.take") {
      host_only(connection, op);
      result = host_.Take(owner, page_of(params));
    } else if (op == "tabs.share") {
      // The person and the agent drive the owner's tabs together: the
      // person's input and navigation take none; tabs.take still does.
      host_only(connection, op);
      if (!params.contains("share") || !params.at("share").is_bool())
        throw Refused("invalid_request", "tabs.share says share: true or false");
      result = host_.Share(owner, params.at("share").as_bool());
    } else if (op == "tabs.release") {
      result = host_.Release(owner, page_of(params),
                             connection.role == Role::host ? Control::human : Control::agent);
    } else if (op == "view.attach") {
      host_only(connection, op);
      const int page = page_of(params);
      host_.TabOf(owner, page);
      const auto& sink = params.contains("sink") ? params.at("sink") : Json{};
      const bool replace_view = params.contains("replace") && params.at("replace") == Json(true);
      if (sink_kind(sink) == "remote-layer") {
        // The page's own compositor output, hosted with a CALayerHost: the
        // reply's contextId is a bearer capability to display the page,
        // given only to a host.
        if (!host_.LayerViews())
          throw Refused("unsupported", "This session's engine has no remote-layer views");
        const auto rect = screen_rect_in(params);
        // The host's backing scale, if it says: the page renders at the scale
        // of the screen under screenRect, which the reply gives.
        (void)scale_in(params);
        bool visible = true;
        if (params.contains("visible")) {
          if (!params.at("visible").is_bool())
            throw Refused("invalid_input", "visible is true or false");
          visible = params.at("visible").as_bool();
        }
        bool menus = false;
        if (params.contains("menus")) {
          if (!params.at("menus").is_bool())
            throw Refused("invalid_input", "menus is true or false");
          menus = params.at("menus").as_bool();
          if (menus && !host_.HostEvents())
            throw Refused("unsupported", "This session's engine sends no menus");
        }
        const auto view = host_.AttachLayer(owner, page, rect, visible, replace_view, menus);
        result = layer_json(view);
        result["view"] = page;
        result["sink"] = "remote-layer";
        result["contextId"] = static_cast<std::int64_t>(view.context_id);
        result["engine"] = Json{{"pid", view.pid}};
        if (params.contains("menus")) result["menus"] = menus;
        return reply1(id, std::move(result));
      }
      if (!sink.is_object() || text_in(sink, "kind") != "mach-bootstrap")
        throw Refused("unsupported",
                      "This session's views use a mach-bootstrap or remote-layer sink");
#ifndef __APPLE__
      throw Refused("unsupported", "Mach sinks exist only on macOS");
#endif
      const auto name = text_in(sink, "name");
      // macOS bootstrap service names are at most 128 bytes (BOOTSTRAP_MAX_NAME_LEN).
      if (!safe_token(name, 128))
        throw Refused("invalid_request", "The sink names the receiver's bootstrap service");
      const bool replace = params.contains("replace") && params.at("replace") == Json(true);
      const auto options = view_options(params);
      if (options.menus && !host_.HostEvents())
        throw Refused("unsupported", "This session's engine sends no menus");
      const auto attached = host_.Attach(owner, page, name, replace, true, options);
      result = Json{{"view", page},
                    {"engine", Json{{"pid", attached.pid}}},
                    {"scale", attached.scale},
                    {"fps", attached.fps},
                    {"format", attached.format}};
      if (params.contains("menus")) result["menus"] = options.menus;
    } else if (op == "view.detach") {
      host_only(connection, op);
      host_.Detach(owner, page_of(params, "view"));
      result = Json{{"detached", true}};
    } else if (op == "view.place") {
      // A remote-layer view's rectangle after its host window moved,
      // resized or changed screens.
      host_only(connection, op);
      const int view = page_of(params, "view");
      result = layer_json(host_.PlaceLayer(owner, view, screen_rect_in(params)));
    } else if (op == "view.visible") {
      // Whether the host shows a remote-layer view: hidden, the page stops
      // drawing (once nothing else needs it) and its layer goes blank.
      host_only(connection, op);
      const int view = page_of(params, "view");
      if (!params.contains("visible") || !params.at("visible").is_bool())
        throw Refused("invalid_input", "visible is true or false");
      host_.ShowLayer(owner, view, params.at("visible").as_bool());
      result = Json{{"visible", params.at("visible")}};
    } else if (op == "view.resize") {
      host_only(connection, op);
      const int view = page_of(params, "view");
      // A remote-layer tab is sized by its rectangle on screen.
      if (host_.TabOf(owner, view).layer) {
        result = layer_json(host_.PlaceLayer(owner, view, screen_rect_in(params)));
        return reply1(id, std::move(result));
      }
      const int width = static_cast<int>(number_in(params, "width", 1, INT_MAX));
      const int height = static_cast<int>(number_in(params, "height", 1, INT_MAX));
      const double scale = host_.Resize(owner, view, width, height, scale_in(params));
      result = Json{{"width", width}, {"height", height}, {"scale", scale}};
    } else if (op == "view.screen") {
      host_only(connection, op);
      if (!host_.Screens())
        throw Refused("unsupported", "This session's engine takes no display from its host");
      host_.SetScreen(owner, page_of(params, "view"), screen_fields(params));
      result = Json{{"screen", params.at("screen")}};
    } else if (op == "view.screenshot") {
      const int page = page_of(params);
      auto shot = host_.Screenshot(owner, page);
      const auto& to = params.contains("to") ? params.at("to") : Json("inline");
      if (to.is_object()) {
        auto path = text_in(to, "file");
        // An agent's file is a new one in the files root, made exclusively; a
        // host's is any absolute path, replaced if it is there.
        const bool confined = connection.role == Role::agent && host_.Files();
        if (confined) {
          try {
            path = host_.Files()->check(path, FileUse::create);
          } catch (const PathRefused& refused) {
            throw Refused(PathRefused::code, refused.what());
          }
        } else if (path.empty() || !std::filesystem::path(path).is_absolute())
          throw Refused("invalid_request", "to.file is an absolute path");
        const auto bytes = decode_base64(shot.at("base64").as_string());
        const int fd = ::open(
            path.c_str(),
            O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | (confined ? O_EXCL : O_TRUNC), 0600);
        if (fd < 0) throw Refused("failed", "Cannot write " + path + ": " + std::strerror(errno));
        std::size_t offset = 0;
        while (offset < bytes.size()) {
          const auto n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) {
            // Part of a picture is no picture: nothing is left where it was going.
            ::close(fd);
            ::unlink(path.c_str());
            throw Refused("failed", "Cannot write " + path);
          }
          offset += static_cast<std::size_t>(n);
        }
        ::close(fd);
        result = Json{{"path", path},
                      {"mimeType", "image/png"},
                      {"bytes", static_cast<std::int64_t>(bytes.size())}};
      } else if (to == Json("inline")) {
        result = std::move(shot);
      } else {
        throw Refused("invalid_request", "to is \"inline\" or {\"file\": ABSOLUTE}");
      }
    } else if (op == "input.pointer" || op == "input.wheel" || op == "input.key" ||
               op == "input.text") {
      host_only(connection, op);
      const int view = page_of(params, "view");
      host_.TabOf(owner, view);
      for (auto& step : input_steps(op, params))
        submit(host_, connection, view, op, std::move(step), false);
      std::string failure;
      settle(host_, connection, 0, &failure);
      if (!failure.empty()) throw Refused("failed", failure);
      result = Json::object{};
    } else if (op == "input.batch") {
      // Several events in order, one reply once the engine has taken them all.
      host_only(connection, op);
      const int view = page_of(params, "view");
      host_.TabOf(owner, view);
      if (!params.contains("events") || !params.at("events").is_array() ||
          params.at("events").as_array().empty() || params.at("events").as_array().size() > 1000)
        throw Refused("invalid_input", "A batch has 1 to 1000 events");
      std::vector<std::pair<std::string, InputStep>> steps;
      for (const auto& event : params.at("events").as_array()) {
        if (!event.is_object() || !event.contains("op") || !event.at("op").is_string() ||
            event.at("op") == Json("input.batch"))
          throw Refused("invalid_input", "Each event names its input op");
        for (auto& step : input_steps(event.at("op").as_string(), event))
          steps.emplace_back(event.at("op").as_string(), std::move(step));
      }
      for (auto& [name, step] : steps)
        submit(host_, connection, view, name, std::move(step), false);
      std::string failure;
      settle(host_, connection, 0, &failure);
      if (!failure.empty()) throw Refused("failed", failure);
      result = Json{{"count", static_cast<std::int64_t>(params.at("events").as_array().size())}};
    } else if (op == "view.zoom") {
      // Page zoom: Chrome's steps (in, out, reset) or a factor, as a pinch
      // sets it. With neither, the zoom as it is.
      host_only(connection, op);
      const int view = page_of(params, "view");
      Json fields{{"command", "host"}, {"action", "zoom"}, {"zoom", "get"}};
      if (params.contains("command") && params.contains("factor"))
        throw Refused("invalid_input", "A zoom is a command or a factor");
      if (params.contains("command")) {
        const auto command = text_in(params, "command");
        if (command != "in" && command != "out" && command != "reset")
          throw Refused("invalid_input", "A zoom command is in, out or reset");
        fields["zoom"] = command;
      } else if (params.contains("factor")) {
        fields["zoom"] = "set";
        fields["factor"] = number_in(params, "factor", 0.25, 5);
      }
      const auto reply = host_.ViewCommand(owner, view, std::move(fields));
      if (!reply.is_object() || !reply.contains("factor") || !reply.at("factor").is_number())
        throw Refused("failed", "The engine returned no zoom");
      result = Json{{"factor", reply.at("factor")}};
    } else if (op == "find.start" || op == "find.next" || op == "find.previous" ||
               op == "find.stop") {
      // Find in page; matches come as view.find events.
      host_only(connection, op);
      if (!host_.HostEvents()) throw Refused("unsupported", "This session's engine can't find");
      const int view = page_of(params, "view");
      Json fields{{"command", "host"}, {"action", "find"}, {"op", op.substr(5)}};
      if (op == "find.start") {
        if (text_in(params, "text").empty())
          throw Refused("invalid_input", "find.start has the text to find");
        fields["text"] = params.at("text");
        for (const auto* key : {"matchCase", "forward"})
          if (params.contains(key)) {
            if (!params.at(key).is_bool())
              throw Refused("invalid_input", std::string(key) + " is a boolean");
            fields[key] = params.at(key);
          }
      } else if (op == "find.stop" && params.contains("clear")) {
        if (!params.at("clear").is_bool()) throw Refused("invalid_input", "clear is a boolean");
        fields["clear"] = params.at("clear");
      }
      host_.ViewCommand(owner, view, std::move(fields));
      result = Json::object{};
    } else if (op == "menu.answer") {
      // The item chosen in a view.menu (its id), or none to dismiss it.
      host_only(connection, op);
      if (!host_.HostEvents()) throw Refused("unsupported", "This session's engine sends no menus");
      const int view = page_of(params, "view");
      if (!params.contains("menu") || !params.at("menu").is_integer())
        throw Refused("invalid_input", "menu.answer names its menu");
      Json fields{{"command", "host"}, {"action", "menu"}, {"menu", params.at("menu")}};
      if (params.contains("item")) {
        if (!params.at("item").is_integer())
          throw Refused("invalid_input", "A menu item is its integer id");
        fields["item"] = params.at("item");
      }
      try {
        host_.ViewCommand(owner, view, std::move(fields));
      } catch (const Refused&) {
        throw;
      } catch (const std::exception& error) {
        throw Refused("menu_closed", error.what());
      }
      result = Json::object{};
    } else if (op == "tabs.certificate") {
      host_only(connection, op);
      result = host_.Certificate(owner, page_of(params));
    } else if (op == "certificate.accept") {
      // The person accepts what loadError showed them: a loopback server's
      // certificate, for that origin and profile, until the engine ends.
      host_only(connection, op);
      const int page = page_of(params);
      const auto origin = text_in(params, "origin"), sha256 = text_in(params, "sha256");
      if (origin.empty() || sha256.empty())
        throw Refused("invalid_request", "Name the origin and the certificate's sha256");
      host_.AcceptCertificate(owner, page, origin, sha256);
      result = Json{{"accepted", true}};
    } else if (op == "tabs.stop") {
      host_only(connection, op);
      result = host_.Stop(owner, page_of(params));
    } else if (op == "input.ime.set" || op == "input.ime.commit" || op == "input.ime.cancel") {
      host_only(connection, op);
      if (!host_.HostEvents())
        throw Refused("unsupported", "This session's engine has no IME composition");
      const int view = page_of(params, "view");
      host_.TabOf(owner, view);
      const auto what = op.substr(std::string("input.ime.").size());
      Json fields{{"command", "host"}, {"action", "ime"}, {"op", what}};
      if (what != "cancel") {
        if (!params.contains("text") || !params.at("text").is_string())
          throw Refused("invalid_input", "A composition's text is a string");
        fields["text"] = params.at("text");
        if (params.contains("replacement"))
          fields["replacement"] = ime_range(params, "replacement");
        if (what == "set" && params.contains("selection"))
          fields["selection"] = ime_range(params, "selection");
      }
      // Composing and committing text edit the page, so they take the tab.
      host_.Input(owner, view, std::move(fields), what != "cancel");
      result = Json::object{};
    } else if (op == "input.edit") {
      host_only(connection, op);
      if (!host_.HostEvents())
        throw Refused("unsupported", "This session's engine has no edit commands");
      const int view = page_of(params, "view");
      host_.TabOf(owner, view);
      static const std::set<std::string> edits{"copy", "cut",       "paste", "undo",
                                               "redo", "selectAll", "delete"};
      const auto command = text_in(params, "command");
      if (!edits.contains(command))
        throw Refused("invalid_input",
                      "An edit command is copy, cut, paste, undo, redo, selectAll or delete");
      // Copying leaves the page as it is; the rest change it, so take the tab.
      host_.Input(owner, view, Json{{"command", "host"}, {"action", "edit"}, {"edit", command}},
                  command != "copy");
      result = Json::object{};
    } else if (op == "prompt.answer") {
      const auto prompt = text_in(params, "prompt");
      if (prompt.empty()) throw Refused("invalid_request", "Name the prompt");
      result = host_.AnswerPrompt(owner, connection.role == Role::host, prompt, params);
    } else if (op == "agent.call") {
      const auto tool = text_in(params, "tool");
      if (tool.empty()) throw Refused("invalid_request", "A tool call names its tool");
      if (!connection.tools.contains(tool)) {
        if (host_.Tools().contains(tool))
          throw Refused("forbidden", "This connection's grant does not include " + tool);
        throw Refused("unknown_tool", "Not a session tool: " + tool);
      }
      const int page = page_of(params);
      const Json arguments =
          params.contains("arguments") ? params.at("arguments") : Json(Json::object{});
      if (!arguments.is_object()) throw Refused("invalid_request", "Tool arguments are an object");
      std::optional<std::uint64_t> expected;
      if (params.contains("expectGeneration")) {
        if (!params.at("expectGeneration").is_integer() ||
            params.at("expectGeneration").as_int() < 1)
          throw Refused("invalid_request", "expectGeneration is a positive integer");
        expected = static_cast<std::uint64_t>(params.at("expectGeneration").as_int());
      }
      auto called = host_.Agent(owner, page, tool, arguments, Claim::before, expected,
                                &connection.tools, connection.role == Role::agent);
      result = Json{{"result", std::move(called.result)},
                    {"generation", static_cast<std::int64_t>(called.generation)}};
      if (called.control_lost) result["controlLost"] = true;
    } else if (op == "agent.catalog") {
      result = Json{{"tools", host_.Catalog(connection.tools)}};
    } else if (op == "events.next") {
      if (!params.contains("cursor") || !params.at("cursor").is_integer() ||
          params.at("cursor").as_int() < 0)
        throw Refused("invalid_request", "events.next takes the cursor it last got, or 0");
      const auto timeout = params.contains("timeoutMs") && params.at("timeoutMs").is_integer()
                               ? std::clamp<std::int64_t>(params.at("timeoutMs").as_int(), 0, 25000)
                               : 20000;
      result =
          host_.NextEvents(peer.id, owner, static_cast<std::uint64_t>(params.at("cursor").as_int()),
                           std::chrono::milliseconds(timeout));
    } else {
      throw Refused("invalid_request", "Unknown op: " + op);
    }
    auto reply = reply1(id, std::move(result));
    if (connection.max_bytes) {
      const auto size = reply.dump().size();
      if (size > *connection.max_bytes)
        return error1(id, "reply_too_large",
                      "The reply is " + std::to_string(size) +
                          " bytes, over this client's maxMessageBytes; for a "
                          "screenshot use to:{file}");
    }
    return reply;
  } catch (const Refused& refused) {
    return error1(id, refused.code, refused.what());
  } catch (const std::exception& error) {
    return error1(id, "failed", error.what());
  }
}

}  // namespace suitecut::session
