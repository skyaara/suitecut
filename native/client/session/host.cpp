// SPDX-License-Identifier: MIT
// See host.hpp. tests/unit/shared_session_test.cpp pins protocol 0's behaviour.
#include "host.hpp"
#include <algorithm>
#include <cctype>

#include "suitecut/agent_tools.hpp"

#include <openssl/rand.h>

#include <unistd.h>

#include <algorithm>
#include <climits>
#include <filesystem>
#include <limits>
#include <system_error>
#include <tuple>

namespace suitecut::session {
namespace {
using Clock = std::chrono::steady_clock;
// The engine's refusal of a command on a page whose renderer died
// (native/browser/page/commands.cc), of a recovery on a live page, and of
// one whose load was stopped (recovery_controller.inc).
constexpr const char* kRendererTerminated = "Browser renderer terminated";
constexpr const char* kRecoveryNotNeeded = "requires a failed, open page";
constexpr const char* kRecoveryStopped = "Native renderer recovery was stopped";
// What a host or agent is told for a command on a crashed tab.
constexpr const char* kPageCrashed = "The page crashed. Navigate or reload the tab to recover it.";
// What a call is told when tabs.stop ends the load it waits for.
constexpr const char* kLoadStopped = "The load was stopped before the tab's page could open";
// How long a recovery waits for the engine's pagerecovered to reach Pump,
// once the engine has answered; it is sent before the answer.
constexpr auto kRecoveredWait = std::chrono::seconds(5);
// The longest timeout the engine takes on a command (native/browser/page/commands.cc).
constexpr std::chrono::milliseconds kLongestCommand{300000};

// Why |path| cannot answer a chooser in |mode|, or "". A path to read is
// absolute, exists and is a readable regular file, or a directory for a
// folder; a path to save to is absolute, in a writable directory, and not a
// directory itself.
std::string path_problem(const std::string& mode, const std::string& path) {
  namespace fs = std::filesystem;
  if (path.empty() || path.find('\0') != std::string::npos || !fs::path(path).is_absolute())
    return "Not an absolute path: " + path;
  std::error_code error;
  const auto status = fs::status(path, error);
  if (mode == "save") {
    if (fs::is_directory(status)) return "A directory, not a file: " + path;
    const auto parent = fs::path(path).parent_path();
    if (!fs::is_directory(parent, error) || ::access(parent.c_str(), W_OK) != 0)
      return "Not in a writable directory: " + path;
    return "";
  }
  if (error || !fs::exists(status)) return "No such file: " + path;
  if (mode == "openFolder" ? !fs::is_directory(status) : !fs::is_regular_file(status))
    return (mode == "openFolder" ? "Not a directory: " : "Not a regular file: ") + path;
  if (::access(path.c_str(), R_OK) != 0) return "Not readable: " + path;
  return "";
}
}  // namespace

const char* control_name(Control control) {
  switch (control) {
    case Control::unclaimed:
      return "unclaimed";
    case Control::agent:
      return "agent";
    case Control::human:
      return "human";
  }
  return "unclaimed";
}

bool safe_token(const std::string& value, std::size_t maximum) {
  if (value.empty() || (maximum && value.size() > maximum)) return false;
  for (const unsigned char c : value)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '-' || c == '_' || c == ':'))
      return false;
  return true;
}

std::string Storage::Wire() const {
  switch (kind) {
    case Kind::standard:
      return "default";
    case Kind::incognito:
      return "incognito";
    case Kind::saved:
      return name;
  }
  return "default";
}

bool saved_profile_name(const std::string& value) {
  if (value.empty() || value.size() > 64) return false;
  for (const unsigned char c : value)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
          c == '_'))
      return false;
  std::string lower;
  for (const unsigned char c : value) lower.push_back(static_cast<char>(std::tolower(c)));
  return lower != "default" && lower != "incognito";
}

Host::Host(HostOptions options)
    : options_(std::move(options)),
      browser_(std::make_unique<Browser>(Browser::launch(options_.launch))),
      files_root_(options_.files_root.empty()
                      ? nullptr
                      : std::make_shared<const FilesRoot>(options_.files_root)),
      transport_(browser_->transport()) {
  // An engine that sends host events says so when it is ready; an older one
  // ignores the switch and this session offers none of them.
  try {
    const auto ready = Json::parse(transport_->ready().header);
    host_events_ = ready.contains("capabilities") && ready.at("capabilities").is_object() &&
                   ready.at("capabilities").contains("hostEvents") &&
                   ready.at("capabilities").at("hostEvents") == Json(true);
    layer_views_ = host_events_ && ready.at("capabilities").contains("layerViews") &&
                   ready.at("capabilities").at("layerViews") == Json(true);
    // An engine from before these sends no loaderror and reloads whatever a
    // recoverPage names.
    load_errors_ = host_events_ && ready.at("capabilities").contains("loadErrors") &&
                   ready.at("capabilities").at("loadErrors") == Json(true);
    certificates_ = host_events_ && ready.at("capabilities").contains("certificates") &&
                    ready.at("capabilities").at("certificates") == Json(true);
    sleeps_ = host_events_ && ready.at("capabilities").contains("sleep") &&
              ready.at("capabilities").at("sleep") == Json(true);
    mutes_ = host_events_ && ready.at("capabilities").contains("mute") &&
             ready.at("capabilities").at("mute") == Json(true);
    screens_ = host_events_ && ready.at("capabilities").contains("hostScreen") &&
               ready.at("capabilities").at("hostScreen") == Json(true);
    recover_target_ = host_events_ && ready.at("capabilities").contains("recoverTarget") &&
                      ready.at("capabilities").at("recoverTarget") == Json(true);
  } catch (...) {
  }
  // Page 1 is the engine's main page; it belongs to nobody, and every owner's
  // tab is a page made for it. Its about:blank renderer and its compositor
  // would idle for the whole session, so the engine closes it now. Context
  // commands still name page 1, and the engine keeps reading them; the
  // page-closed event for it finds no tab.
  try {
    transport_->call_json(Json{{"command", "context"},
                               {"pageId", 1},
                               {"timeoutMs", 5000},
                               {"action", "closePage"},
                               {"params", Json{{"pageId", 1}}}},
                          std::chrono::milliseconds{5000});
  } catch (...) {
  }
  const auto catalog = agent_tool_catalog(options_.tools);
  for (const auto& tool : catalog.as_array()) {
    const auto& name = tool.at("name").as_string();
    // Tabs and engine events belong to this worker, not to one agent.
    if (name == "pages" || name == "events" || name == "profiles") continue;
    tools_.insert(name);
    catalog_.as_array().push_back(tool);
  }
  // The code tool runs scripts over a caller's other tools. It is not in
  // catalog_: what it describes depends on which tools the caller has.
  if (options_.code) tools_.insert("code");
  pump_ = std::thread([this] { Pump(); });
}

Host::~Host() { Close(); }

void Host::Close() {
  if (closed_.exchange(true)) return;
  stopping_ = true;
  changed_.notify_all();
  if (pump_.joinable()) pump_.join();
  {
    std::lock_guard owners(owners_mutex_);
    for (auto& [owner, agent] : owners_) {
      (void)owner;
      std::lock_guard lock(agent->mutex);
      agent->code.reset();
      agent->simple.reset();
      agent->driver.reset();
    }
    owners_.clear();
  }
  {
    std::lock_guard lock(saved_mutex_);
    saved_contexts_.clear();
  }
  if (browser_) browser_->close();
  // With the engine gone, a download still being saved fails at once.
  std::vector<std::thread> savers;
  {
    std::lock_guard lock(savers_mutex_);
    savers = std::move(savers_);
  }
  for (auto& saver : savers)
    if (saver.joinable()) saver.join();
  browser_.reset();
}

void Host::Live() const {
  if (engine_lost_)
    throw Refused("engine_exited", "The shared browser's engine stopped; start the session again");
}

std::optional<int> Host::EnginePid() const { return transport_->process_id(); }

std::string Host::EngineVersion() const {
  try {
    return browser_->version();
  } catch (...) {
    return "";
  }
}

std::set<std::string> Host::ToolsIn(const std::string& groups) const {
  std::set<std::string> out;
  const auto catalog = agent_tool_catalog(groups);
  for (const auto& tool : catalog.as_array()) {
    const auto& name = tool.at("name").as_string();
    if (tools_.contains(name)) out.insert(name);
  }
  // Whatever the groups, a script reaches no tool they leave out.
  if (tools_.contains("code")) out.insert("code");
  return out;
}

Json Host::Catalog(const std::set<std::string>& allowed) const {
  Json::array out;
  for (const auto& tool : catalog_.as_array())
    if (allowed.contains(tool.at("name").as_string())) out.push_back(tool);
  // Its description carries the tools above as the API its scripts call.
  if (allowed.contains("code") && tools_.contains("code")) out.push_back(code_tool(Json(out)));
  return out;
}

Host::OwnerAgent& Host::AgentOf(const std::string& owner) {
  std::lock_guard lock(owners_mutex_);
  auto& slot = owners_[owner];
  if (!slot) {
    // Each owner gets its own driver over the shared Browser: its own active
    // page and refs, and its own lock, so one owner's slow call never holds
    // another's. Browser and Transport are safe to share between threads.
    slot = std::make_unique<OwnerAgent>();
    slot->driver = std::make_unique<AgentDriver>(*browser_);
    slot->driver->set_profile_contexts(
        [this](const std::string& profile) -> const Context& { return SavedContext(profile); });
    slot->driver->set_media_tools(options_.ffmpeg, options_.ffprobe);
    // The navigate tool opens what tabs.open does.
    slot->driver->set_url_schemes(options_.schemes);
    slot->simple = std::make_unique<SimpleAgent>(*slot->driver);
    slot->simple->set_tabs([this, owner, agent = slot.get()](const Json& request, bool check_only) {
      return StepTabs(owner, *agent, request, check_only);
    });
    slot->code = std::make_unique<CodeRunner>(*browser_);
  }
  return *slot;
}

Host::CallResult Host::Agent(const std::string& owner, int page, const std::string& tool,
                             const Json& arguments, Claim claim,
                             std::optional<std::uint64_t> expected,
                             const std::set<std::string>* allowed, bool confined) {
  auto& agent = AgentOf(owner);
  // One call at a time per owner: its driver keeps one active page and one
  // set of refs. Viewer input and navigation never wait for it.
  std::lock_guard calls(agent.mutex);
  if (!agent.driver) throw Refused("engine_exited", "The shared browser is closing");
  SyncPages(owner, agent);
  std::uint64_t held = 0;
  {
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    if (tab.control == Control::human)
      throw Refused("human_in_control",
                    "The person is using this tab. Wait until they hand it back, or ask them.");
    if (expected && *expected != tab.generation)
      throw Refused("stale_generation",
                    "The tab's control changed since generation " + std::to_string(*expected));
    if (claim == Claim::before && tab.control == Control::unclaimed) {
      tab.control = Control::agent;
      ++tab.generation;
      Changed();
      EmitTab(page, tab);
    }
    held = tab.generation;
  }
  // A navigation takes a sleeping tab where it goes; anything else needs the
  // page that slept.
  const Use use(*this, page, AgentRecovery(tool, arguments) ? Wake::none : Wake::loaded);
  struct Switched {
    OwnerAgent& agent;
    ~Switched() { agent.switched.clear(); }
  } switched{agent};
  agent.driver->call("pages", Json{{"action", "switch"}, {"pageId", page}});
  // An owner's host and agents share its driver; this call's role decides
  // its files, under the owner's lock.
  agent.driver->set_files_root(confined ? files_root_ : nullptr);
  struct Unconfine {
    AgentDriver& driver;
    ~Unconfine() { driver.set_files_root(nullptr); }
  } unconfine{*agent.driver};
  CallResult out;
  const auto seen = CrashesSeen(page);
  try {
    AgentCall(agent, page, tool, arguments, claim, held, use.stops(), allowed, out);
  } catch (const Refused&) {
    throw;
  } catch (const PathRefused& refused) {
    throw Refused(PathRefused::code, refused.what());
  } catch (const std::exception& error) {
    // Any other call on a page whose renderer died: say so plainly, and the
    // tab shows crashed even before the engine's packet arrives.
    if (std::string(error.what()).find(kRendererTerminated) == std::string::npos) throw;
    MarkCrashed(page, seen);
    throw Refused("page_crashed", kPageCrashed);
  }
  std::lock_guard lock(state_);
  const auto found = tabs_.find(page);
  if (claim == Claim::after) {
    if (found != tabs_.end() && found->second.control == Control::unclaimed) {
      found->second.control = Control::agent;
      ++found->second.generation;
      Changed();
      EmitTab(page, found->second);
    }
  } else {
    // A person who took the tab meanwhile did not cancel the call (the engine
    // cannot preempt one), but the agent should know it no longer holds it.
    out.control_lost = found == tabs_.end() || found->second.control != Control::agent ||
                       found->second.generation != held;
  }
  out.generation = found != tabs_.end() ? found->second.generation : held;
  return out;
}

void Host::AgentCall(OwnerAgent& agent, int page, const std::string& tool, const Json& arguments,
                     Claim claim, std::uint64_t held, std::uint64_t stops,
                     const std::set<std::string>* allowed, CallResult& out) {
  if (tool == "code") {
    // One script, many calls, all on this tab and under this owner's lock.
    // Each call asks again whose tab it is: a person who takes it stops the
    // script's next call, though not the one already in the engine.
    const auto& reach = allowed ? *allowed : tools_;
    out.result = agent.code->run(arguments, [&](const std::string& name, const Json& input) {
      if (name == "code" || !reach.contains(name))
        throw Refused(tools_.contains(name) ? "forbidden" : "unknown_tool",
                      tools_.contains(name) ? "This connection's grant does not include " + name
                                            : "Not a session tool: " + name);
      {
        std::lock_guard lock(state_);
        const auto found = tabs_.find(page);
        if (found == tabs_.end()) throw Refused("unknown_page", "The tab closed during the run");
        if (found->second.control == Control::human)
          throw Refused("human_in_control",
                        "The person took this tab during the run; its remaining calls were not "
                        "made");
        if (claim == Claim::before && found->second.generation != held)
          throw Refused("stale_generation",
                        "The tab's control changed during the run; its remaining calls were not "
                        "made");
      }
      return Run(agent, name, input);
    });
  } else if (const auto recovery = AgentRecovery(tool, arguments)) {
    // A navigation recovers a crashed tab, and wakes one that sleeps, for an
    // agent as for a person: the recovery goes where the call goes, and its
    // answer is the call's.
    bool recover = Dead(page);
    if (!recover) {
      const auto seen = CrashesSeen(page);
      try {
        out.result = Run(agent, tool, arguments);
      } catch (const std::exception& error) {
        if (std::string(error.what()).find(kRendererTerminated) == std::string::npos) throw;
        MarkCrashed(page, seen);
        recover = true;
      }
    }
    if (recover) {
      // The recovery opens the URL itself, past the driver that checks an agent's URLs.
      if (recovery->first.contains("url")) (void)CheckedUrl(recovery->first.at("url"));
      if (auto recovered = RecoverEngine(page, recovery->first, recovery->second, stops)) {
        out.result = std::move(*recovered);
      } else {
        {
          std::lock_guard lock(state_);
          RefuseStoppedLocked(page, stops);
        }
        out.result = Run(agent, tool, arguments);
      }
    }
  } else {
    out.result = Run(agent, tool, arguments);
  }
}

std::optional<std::pair<Json, std::string>> Host::AgentRecovery(const std::string& tool,
                                                                const Json& arguments) const {
  if (!arguments.is_object()) return std::nullopt;
  auto text = [&](const char* key, const char* fallback) {
    return arguments.contains(key) && arguments.at(key).is_string() ? arguments.at(key).as_string()
                                                                    : std::string(fallback);
  };
  const auto wait = text("waitUntil", "load");
  if (tool == "navigate" && arguments.contains("url") && arguments.at("url").is_string()) {
    // An engine that can't aim a recovery reloads the crashed page instead,
    // so its agent navigates again once the tab is live.
    if (!recover_target_) return std::nullopt;
    return std::pair{Json{{"url", arguments.at("url")}}, wait};
  }
  if (tool != "history") return std::nullopt;
  const auto action = text("action", "");
  if (action == "reload") return std::pair{Json::object{}, wait};
  if ((action == "back" || action == "forward") && recover_target_)
    return std::pair{Json{{"history", action}}, wait};
  return std::nullopt;
}

Json Host::Run(OwnerAgent& agent, const std::string& name, const Json& arguments) {
  auto prepared = arguments;
  if (name == "observe" || name == "act" || name == "wait") {
    if (name == "observe" && !prepared.contains("format")) prepared["format"] = "compact";
    if (name != "observe" && !prepared.contains("response")) prepared["response"] = "compact";
    return agent.simple->call(name, prepared);
  }
  // Refs from a compact observation (e12) name the same targets in the
  // driver's own tools.
  if (prepared.contains("ref") && prepared.at("ref").is_string() &&
      SimpleAgent::short_target(prepared.at("ref").as_string())) {
    prepared["target"] = agent.simple->target_ref(prepared.at("ref").as_string());
    prepared.as_object().erase("ref");
  }
  for (const auto* key : {"target", "source"})
    if (prepared.contains(key)) {
      const auto& target = prepared.at(key);
      if (target.is_object() && target.contains("kind") && target.at("kind") == Json("ref") &&
          target.contains("value") && target.at("value").is_string() &&
          SimpleAgent::short_target(target.at("value").as_string()))
        prepared[key] = agent.simple->target_ref(target.at("value").as_string());
    }
  return agent.driver->call(name, prepared);
}

Json Host::StepTabs(const std::string& owner, OwnerAgent& agent, const Json& request,
                    bool check_only) {
  // The pages tool is kept from agents because tabs are the session's: it
  // opens them in the owner's profile, counts them and tells the hosts. A
  // step reaches that tool from inside a call, after the call's own page was
  // checked, so it gets only what needs no more than that check: the owner's
  // tabs listed, and one of them shown under the rules a call's page is held to.
  const auto action = request.contains("action") && request.at("action").is_string()
                          ? request.at("action").as_string()
                          : std::string("list");
  if (action != "list" && action != "switch")
    throw Refused("forbidden",
                  "In a shared session a tabs step lists the owner's tabs or "
                  "switches to one; the session opens and closes them "
                  "(tabs.open, tabs.close)");
  // A popup an earlier step opened is the owner's as soon as the engine has
  // said so; the driver takes its handle here as it would before a call.
  if (!check_only) SyncPages(owner, agent);
  if (action == "list") {
    if (check_only) return Json{};
    // Asked without an action, the driver lists the pages it holds and asks
    // the browser for none: the default profile's tabs are every owner's.
    // It also holds the worker's own first page, which is nobody's tab.
    auto listed = agent.driver->call("pages");
    Json::array own;
    std::lock_guard lock(state_);
    for (auto& row : listed.at("pages").as_array()) {
      const auto found = tabs_.find(static_cast<int>(row.at("pageId").as_int()));
      if (found != tabs_.end() && found->second.owner == owner) own.push_back(std::move(row));
    }
    listed["pages"] = std::move(own);
    return listed;
  }
  if (!request.contains("pageId") || !request.at("pageId").is_integer() ||
      request.at("pageId").as_int() < 1 ||
      request.at("pageId").as_int() > std::numeric_limits<int>::max())
    throw Refused("invalid_request", "A tabs switch names its pageId");
  if (check_only) return Json{};
  const int page = static_cast<int>(request.at("pageId").as_int());
  {
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    if (tab.control == Control::human)
      throw Refused("human_in_control",
                    "The person is using this tab. Wait until they hand it back, or ask them.");
    if (tab.control == Control::unclaimed) {
      tab.control = Control::agent;
      ++tab.generation;
      Changed();
      EmitTab(page, tab);
    }
  }
  agent.switched.push_back(std::make_unique<Use>(*this, page, Wake::loaded));
  return agent.driver->call("pages", Json{{"action", "switch"}, {"pageId", page}});
}

std::string Host::CheckedUrl(const Json& value) const {
  if (!value.is_string()) throw Refused("invalid_url", "A URL must be a string");
  const auto& url = value.as_string();
  for (const auto& scheme : options_.schemes) {
    // http and https need their authority; other allowed schemes (about,
    // data) have none.
    const bool web = scheme == "http" || scheme == "https";
    if (url.starts_with(scheme + (web ? "://" : ":"))) return url;
  }
  if (options_.schemes == std::set<std::string>{"http", "https"})
    throw Refused("invalid_url", "Only http and https URLs open in the shared browser");
  std::string names;
  for (const auto& scheme : options_.schemes) names += (names.empty() ? "" : ", ") + scheme;
  throw Refused("invalid_url", "Only " + names + " URLs open in the shared browser");
}

void Host::BindStorage(const std::string& owner, const std::optional<Storage>& requested) {
  if (!requested) return;
  std::lock_guard lock(state_);
  const auto bound = storage_.find(owner);
  const auto current = bound == storage_.end() ? Storage{} : bound->second;
  if (current == *requested) return;
  const char* in_use = "This owner's tabs are open in another profile; close them first";
  if (opening_.contains(owner)) throw Refused("profile_in_use", in_use);
  for (const auto& [page, tab] : tabs_)
    if (tab.owner == owner) throw Refused("profile_in_use", in_use);
  storage_[owner] = *requested;
}

Storage Host::StorageOf(const std::string& owner) {
  std::lock_guard lock(state_);
  const auto found = storage_.find(owner);
  return found == storage_.end() ? Storage{} : found->second;
}

Json Host::ImportCookies(const Storage& storage, const Json& cookies) {
  if (storage.kind == Storage::Kind::incognito)
    throw Refused("invalid_request", "Cookies are imported into a saved or the default profile");
  if (!cookies.is_array()) throw Refused("invalid_request", "cookies is a list");
  const auto& list = cookies.as_array();
  for (const auto& cookie : list)
    if (!cookie.is_object()) throw Refused("invalid_request", "Each cookie is an object");
  Live();
  std::lock_guard imports(import_mutex_);
  // A call fails at once when the engine dies, but the pump notices only on
  // its next poll (every 250 ms): give it that long before calling a failure
  // a refusal.
  const auto died = [&] {
    for (int wait = 0; wait < 8 && !engine_lost_; ++wait)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return engine_lost_.load();
  };
  const auto exited = [] {
    return Refused("engine_exited",
                   "The shared browser closed during the import; some cookies may have been "
                   "added");
  };
  const Context* saved = nullptr;
  if (storage.kind == Storage::Kind::saved) {
    try {
      saved = &SavedContext(storage.name);
    } catch (const std::exception& error) {
      if (died()) throw exited();
      throw Refused("profile_unavailable", error.what());
    }
  }
  const auto add = [&](Json batch) {
    if (saved)
      saved->add_cookies(std::move(batch));
    else
      browser_->add_default_cookies(std::move(batch));
  };
  // The engine takes or refuses a batch whole, so a refused batch is tried
  // cookie by cookie: one bad cookie costs only itself.
  std::size_t imported = 0, refused = 0;
  for (std::size_t begin = 0; begin < list.size(); begin += kImportBatch) {
    const auto end = std::min(list.size(), begin + kImportBatch);
    Json::array batch(list.begin() + static_cast<std::ptrdiff_t>(begin),
                      list.begin() + static_cast<std::ptrdiff_t>(end));
    try {
      add(Json(batch));
      imported += batch.size();
      continue;
    } catch (const Refused&) {
      throw;
    } catch (const std::exception&) {
      if (died()) throw exited();
    }
    for (auto& cookie : batch) {
      try {
        add(Json(Json::array{std::move(cookie)}));
        ++imported;
      } catch (const std::exception&) {
        if (!Alive()) throw exited();
        ++refused;
      }
    }
  }
  if (refused && died()) throw exited();
  return Json{{"imported", static_cast<std::int64_t>(imported)},
              {"refused", static_cast<std::int64_t>(refused)},
              {"profile", storage.Wire()}};
}

const Context& Host::SavedContext(const std::string& profile) {
  std::lock_guard lock(saved_mutex_);
  auto found = saved_contexts_.find(profile);
  if (found == saved_contexts_.end())
    found =
        saved_contexts_.emplace(profile, browser_->new_context(Json{{"profile", profile}})).first;
  return found->second;
}

Json Host::Open(const std::string& owner, Control control, const std::optional<std::string>& url,
                bool layer) {
  if (layer && !layer_views_)
    throw Refused("unsupported", "This session's engine has no remote-layer views");
  auto& agent = AgentOf(owner);
  int page = 0;
  {
    std::lock_guard calls(agent.mutex);
    if (!agent.driver) throw Refused("engine_exited", "The shared browser is closing");
    SyncPages(owner, agent);
    // The profile is read and the tab counted as opening in one step: a
    // hello can't move the owner to another profile until the tab is in.
    Storage storage;
    {
      std::lock_guard lock(state_);
      if (const auto found = storage_.find(owner); found != storage_.end()) storage = found->second;
      ++opening_[owner];
    }
    struct Opening {
      Host& host;
      const std::string& owner;
      ~Opening() {
        std::lock_guard lock(host.state_);
        if (--host.opening_[owner] <= 0) host.opening_.erase(owner);
      }
    } opening{*this, owner};
    Json request{{"action", "new"}};
    if (storage.kind == Storage::Kind::saved) request["profile"] = storage.name;
    if (storage.kind == Storage::Kind::incognito) request["incognito"] = true;
    Json created;
    try {
      created =
          layer ? agent.driver->open_layer_page(request) : agent.driver->call("pages", request);
    } catch (const std::exception& error) {
      if (storage.kind != Storage::Kind::saved || !Alive()) throw;
      throw Refused("profile_unavailable", error.what());
    }
    page = static_cast<int>(created.at("pageId").as_int());
    std::lock_guard lock(state_);
    auto& tab = tabs_[page];
    tab.owner = owner;
    tab.storage = storage;
    tab.control = control;
    tab.layer = layer;
    Changed();
    EmitTab(page, tab);
  }
  bool dialogs = false, person = false;
  {
    std::lock_guard lock(state_);
    const auto found = prompt_hosts_.find(owner);
    dialogs = found != prompt_hosts_.end() && !found->second.empty();
    person = PersonHost(owner);
  }
  if (dialogs || person) Hold({page}, dialogs ? 1 : -1, person ? 1 : -1);
  // Navigation runs without the agent lock: a slow page doesn't hold the
  // owner's agent calls. Its outcome is the tab's state, which watch reports.
  if (url) NavigateEngine(page, Json{{"command", "navigate"}, {"url", *url}});
  return Describe(page);
}

void Host::CloseTab(const std::string& owner, int page) {
  auto& agent = AgentOf(owner);
  std::lock_guard calls(agent.mutex);
  if (!agent.driver) throw Refused("engine_exited", "The shared browser is closing");
  SyncPages(owner, agent);
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
  }
  agent.driver->call("pages", Json{{"action", "close"}, {"pageId", page}});
  std::lock_guard lock(state_);
  if (tabs_.erase(page)) Emit(owner, Json{{"type", "tab.closed"}, {"page", page}});
  views_.erase(page);
  layer_views_attached_.erase(page);
  scales_.erase(page);
  Changed();
}

Json Host::Navigate(const std::string& owner, int page, Json fields) {
  {
    std::lock_guard lock(state_);
    TakeByPersonLocked(owner, page, Owned(owner, page));
  }
  // A page showing a dialog is blocked in it, so a navigation would wait for
  // the dialog's deadline. The person navigating has moved on: dismiss its
  // alerts, confirms and prompts, as closed. A beforeunload stays theirs to
  // answer, since it is about this very navigation.
  std::vector<std::string> dismiss;
  {
    std::lock_guard lock(state_);
    for (auto& [id, prompt] : prompts_)
      if (prompt.page == page && prompt.kind == "dialog" && prompt.outcome.empty() &&
          prompt.info.at("dialog") != Json("beforeunload")) {
        prompt.outcome = "closed";
        dismiss.push_back(prompt.engine_id);
      }
  }
  for (const auto& engine_id : dismiss) {
    try {
      Engine(page, Json{{"command", "dialog"},
                        {"action", "answer"},
                        {"dialogId", engine_id},
                        {"accept", false},
                        {"promptText", ""}});
    } catch (...) {
      // It closed meanwhile; its prompt.closed comes from the engine.
    }
  }
  NavigateEngine(page, std::move(fields));
  return Describe(page);
}

Json Host::Certificate(const std::string& owner, int page) {
  if (!certificates_) throw Refused("unsupported", "This engine does not report certificates");
  std::lock_guard lock(state_);
  auto out = Owned(owner, page).certificate;
  out["page"] = page;
  return out;
}
void Host::AcceptCertificate(const std::string& owner, int page, const std::string& origin,
                             const std::string& sha256) {
  if (!certificates_) throw Refused("unsupported", "This engine accepts no certificates");
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
  }
  try {
    Engine(page, Json{{"command", "host"},
                      {"action", "certificate"},
                      {"origin", origin},
                      {"sha256", sha256}});
  } catch (const suitecut::CommandError& error) {
    throw Refused("not_acceptable", error.what());
  }
}
Json Host::Stop(const std::string& owner, int page) {
  if (!host_events_) throw Refused("unsupported", "This engine cannot stop a load for a host");
  {
    std::lock_guard lock(state_);
    TakeByPersonLocked(owner, page, Owned(owner, page));
  }
  const Use use(*this, page, Wake::none);
  std::optional<suitecut::Request> request;
  {
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    // A crashed or sleeping tab loads nothing but its recovery. One whose
    // callers gave up on it still loads in the engine, which says so.
    const bool recovering = sleeps_ && (tab.recovering || tab.loading);
    if (sleeps_) ++tab.stops;
    // Sent with state_ held, as a recovery is: whichever comes first here
    // reaches the engine first. A page that came up meanwhile stops loading
    // by the same command.
    if (recovering || !(tab.crashed || tab.sleeping))
      request = Submit(page, Json{{"command", "host"}, {"action", "stop"}});
  }
  if (request) Answer(*request);
  return Describe(page);
}

Json Host::Take(const std::string& owner, int page) {
  {
    std::lock_guard lock(state_);
    TakeLocked(page, Owned(owner, page));
  }
  return Describe(page);
}

Json Host::Share(const std::string& owner, bool share) {
  std::lock_guard lock(state_);
  if (share)
    sharing_.insert(owner);
  else
    sharing_.erase(owner);
  return Json{{"share", share}};
}

void Host::HostOpened(std::uint64_t connection, const std::string& owner) {
  std::lock_guard lock(state_);
  hosts_[owner].insert(connection);
}

void Host::TakeByPersonLocked(const std::string& owner, int page, Tab& tab) {
  // Sharing spares only the agent's tab: a tab the person opened, or left
  // unclaimed, is theirs at their first input, as without sharing.
  if (!sharing_.contains(owner) || tab.control != Control::agent) TakeLocked(page, tab);
}

void Host::TakeLocked(int page, Tab& tab) {
  if (tab.control == Control::human) return;
  tab.control = Control::human;
  ++tab.generation;
  Changed();
  EmitTab(page, tab);
}

Json Host::Release(const std::string& owner, int page, Control from) {
  std::lock_guard lock(state_);
  auto& tab = Owned(owner, page);
  if (tab.control == from) {
    tab.control = Control::unclaimed;
    ++tab.generation;
    Changed();
    EmitTab(page, tab);
  }
  return TabJson(page, tab, "");
}

Tab Host::TabOf(const std::string& owner, int page) {
  std::lock_guard lock(state_);
  return Owned(owner, page);
}

AttachedView Host::Attach(const std::string& owner, int page, const std::string& port, bool replace,
                          bool exclusive, const ViewOptions& view) {
  {
    std::lock_guard lock(state_);
    if (Owned(owner, page).layer)
      throw Refused("unsupported", "A remote-layer tab is shown with the remote-layer sink");
    if (exclusive && views_.contains(page) && !replace)
      throw Refused("view_busy", "The tab already has a view; pass replace to move it");
  }
  const Use use(*this, page);
  const auto pid = transport_->process_id();
  if (!pid) throw Refused("unsupported", "This engine can't share frames");
  const int fps = view.fps ? view.fps : options_.view_fps;
  // The scale first, so the first frame the viewer gets is already at it.
  const double scale = Rescale(
      page, Json{{"command", "viewport"}, {"scale", view.scale.value_or(options_.view_scale)}});
  try {
    Engine(
        page,
        Json{{"command", "surfaceOutput"}, {"port", port}, {"format", view.format}, {"fps", fps}});
  } catch (...) {
    // No view came of it: the tab goes back to the scale of one nobody watches.
    if (scale != options_.launch.scale) try {
        Rescale(page, Json{{"command", "viewport"}, {"scale", options_.launch.scale}});
      } catch (const std::exception&) {
      }
    throw;
  }
  // Menus as events, or back to none (a view that replaces one that took them).
  if (host_events_) try {
      Engine(page, Json{{"command", "host"}, {"action", "menus"}, {"enabled", view.menus}});
    } catch (const std::exception&) {
      if (view.menus) throw Refused("unsupported", "This session's engine has no native menus");
    }
  std::lock_guard lock(state_);
  views_.insert(page);
  return AttachedView{*pid, scale, fps, view.format};
}

void Host::Detach(const std::string& owner, int page) {
  bool layer = false;
  {
    std::lock_guard lock(state_);
    layer = Owned(owner, page).layer;
  }
  // A layer view's detach revokes its context id: the host's layer goes blank.
  if (layer)
    Engine(page, Json{{"command", "layerView"}, {"action", "detach"}});
  else
    Engine(page, Json{{"command", "surfaceOutput"}, {"port", Json{}}});
  if (host_events_) try {
      Engine(page, Json{{"command", "host"}, {"action", "menus"}, {"enabled", false}});
    } catch (const std::exception&) {
    }
  // Back to the screen and the scale of a tab nobody watches.
  bool screened = false;
  {
    std::lock_guard lock(state_);
    screened = screened_.erase(page) > 0;
  }
  if (screened) try {
      Engine(page, Json{{"command", "screen"}});
    } catch (const std::exception&) {
    }
  if (!layer && ScaleOf(page) != options_.launch.scale) try {
      Rescale(page, Json{{"command", "viewport"}, {"scale", options_.launch.scale}});
    } catch (const std::exception&) {
    }
  std::lock_guard lock(state_);
  views_.erase(page);
  layer_views_attached_.erase(page);
}

void Host::SetScreen(const std::string& owner, int page, Json fields) {
  {
    std::lock_guard lock(state_);
    if (Owned(owner, page).layer)
      throw Refused("unsupported", "A remote-layer view has the display its screenRect is on");
  }
  const Use use(*this, page);
  const bool given = fields.contains("screen");
  fields["command"] = "screen";
  Engine(page, std::move(fields));
  std::lock_guard lock(state_);
  if (given)
    screened_.insert(page);
  else
    screened_.erase(page);
}

namespace {
LayerView layer_view_of(const Json& reply) {
  LayerView view;
  if (!reply.is_object() || !reply.contains("width") || !reply.at("width").is_integer() ||
      !reply.contains("height") || !reply.at("height").is_integer() || !reply.contains("scale") ||
      !reply.at("scale").is_number())
    throw Refused("failed", "The engine returned no layer view");
  view.width = static_cast<int>(reply.at("width").as_int());
  view.height = static_cast<int>(reply.at("height").as_int());
  view.scale = reply.at("scale").as_double();
  return view;
}
}  // namespace

LayerView Host::AttachLayer(const std::string& owner, int page, const ScreenRect& rect,
                            bool visible, bool replace, bool menus) {
  {
    std::lock_guard lock(state_);
    if (!Owned(owner, page).layer)
      throw Refused("unsupported",
                    "Only a tab opened with sink remote-layer has a remote-layer view");
    if (views_.contains(page) && !replace)
      throw Refused("view_busy", "The tab already has a view; pass replace to move it");
  }
  const Use use(*this, page);
  const auto pid = transport_->process_id();
  if (!pid) throw Refused("unsupported", "This engine can't share its layers");
  // A replaced view's id is revoked first: the earlier host shows nothing.
  bool attached = false;
  {
    std::lock_guard lock(state_);
    attached = views_.contains(page);
  }
  if (attached) {
    Engine(page, Json{{"command", "layerView"}, {"action", "detach"}});
    // Detached from here on, whether or not the new attach succeeds.
    std::lock_guard lock(state_);
    views_.erase(page);
    layer_views_attached_.erase(page);
  }
  const auto reply = Engine(page, Json{{"command", "layerView"},
                                       {"action", "attach"},
                                       {"screenRect", rect.Wire()},
                                       {"visible", visible}});
  auto view = layer_view_of(reply);
  view.pid = *pid;
  std::uint64_t context = 0;
  try {
    if (reply.contains("contextId") && reply.at("contextId").is_string())
      context = std::stoull(reply.at("contextId").as_string());
  } catch (const std::exception&) {
  }
  if (!context || context > 0xffffffffull)
    throw Refused("failed", "The engine returned no layer context");
  view.context_id = static_cast<std::uint32_t>(context);
  if (host_events_) try {
      Engine(page, Json{{"command", "host"}, {"action", "menus"}, {"enabled", menus}});
    } catch (const std::exception&) {
      if (menus) throw Refused("unsupported", "This session's engine has no native menus");
    }
  std::lock_guard lock(state_);
  views_.insert(page);
  layer_views_attached_.insert(page);
  scales_[page] = view.scale;
  return view;
}

LayerView Host::PlaceLayer(const std::string& owner, int page, const ScreenRect& rect) {
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
    if (!layer_views_attached_.contains(page))
      throw Refused("unknown_view", "The tab has no remote-layer view");
  }
  auto view = layer_view_of(Engine(
      page, Json{{"command", "layerView"}, {"action", "place"}, {"screenRect", rect.Wire()}}));
  std::lock_guard lock(state_);
  scales_[page] = view.scale;
  return view;
}

void Host::ShowLayer(const std::string& owner, int page, bool visible) {
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
    if (!layer_views_attached_.contains(page))
      throw Refused("unknown_view", "The tab has no remote-layer view");
  }
  Engine(page, Json{{"command", "layerView"}, {"action", "visible"}, {"visible", visible}});
}

Json Host::Screenshot(const std::string& owner, int page) {
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
  }
  const Use use(*this, page, Wake::loaded);
  // What the person sees, for the app's composer. A viewer's request: it
  // reads the tab without taking it, and works while a person or the agent
  // holds it. It goes to the engine directly: a Page handle from
  // Browser::page owns the page and would close the tab when it goes.
  const auto shot = Engine(page,
                           Json{{"command", "artifact"},
                                {"action", "screenshot"},
                                {"format", "png"},
                                {"scale", "css"},
                                {"caret", "hide"},
                                {"animations", "allow"},
                                {"fullPage", false},
                                {"omitBackground", false},
                                {"maskColor", "#FF00FF"}},
                           std::chrono::milliseconds(30000));
  if (!shot.contains("data") || !shot.at("data").is_string())
    throw Refused("failed", "The engine returned no screenshot");
  return Json{{"base64", shot.at("data")}, {"mimeType", "image/png"}};
}

double Host::Resize(const std::string& owner, int page, int width, int height,
                    std::optional<double> scale) {
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
  }
  const Use use(*this, page);
  // No suitecut size cap; the engine and CEF enforce theirs.
  Json fields{{"command", "viewport"}, {"width", width}, {"height", height}};
  if (scale) fields["scale"] = *scale;
  return Rescale(page, std::move(fields));
}

double Host::Rescale(int page, Json fields) {
  const auto reply = Engine(page, std::move(fields));
  std::lock_guard lock(state_);
  // An engine that predates per-view scale leaves it out of its reply.
  if (reply.is_object() && reply.contains("scale") && reply.at("scale").is_number())
    scales_[page] = reply.at("scale").as_double();
  const auto found = scales_.find(page);
  return found == scales_.end() ? options_.launch.scale : found->second;
}

double Host::ScaleOf(int page) const {
  std::lock_guard lock(state_);
  const auto found = scales_.find(page);
  return found == scales_.end() ? options_.launch.scale : found->second;
}

void Host::Input(const std::string& owner, int page, Json fields, bool takes) {
  auto request = SubmitInput(owner, page, std::move(fields), takes);
  Settle(request);
}

suitecut::Request Host::SubmitInput(const std::string& owner, int page, Json fields, bool takes) {
  {
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    if (takes) TakeByPersonLocked(owner, page, tab);
  }
  // Until the engine has it: what it is still doing keeps the tab awake there.
  const Use use(*this, page);
  fields["pageId"] = page;
  return transport_->submit_json(std::move(fields), std::chrono::milliseconds(30000));
}

void Host::Settle(suitecut::Request& request) {
  const auto packet = request.result.get();
  const auto header = Json::parse(packet.header);
  if (header.contains("ok") && header.at("ok").is_bool() && !header.at("ok").as_bool())
    EngineRefused(header);
}

void Host::EngineRefused(const Json& header) {
  const auto message = header.contains("error") && header.at("error").is_string()
                           ? header.at("error").as_string()
                           : std::string("Engine refused the command");
  if (message.find(kRendererTerminated) != std::string::npos)
    throw Refused("page_crashed", kPageCrashed);
  throw suitecut::CommandError::from(header);
}

Json Host::ViewCommand(const std::string& owner, int page, Json fields) {
  {
    std::lock_guard lock(state_);
    Owned(owner, page);
  }
  const Use use(*this, page);
  return Engine(page, std::move(fields));
}

void Host::Notify(const std::string& owner, Json event) {
  std::lock_guard lock(state_);
  Emit(owner, std::move(event));
}

Json Host::Watch(const std::string& owner, std::uint64_t cursor,
                 std::chrono::milliseconds timeout) {
  std::uint64_t version = 0;
  {
    std::unique_lock lock(state_);
    changed_.wait_for(lock, timeout, [&] { return version_ > cursor || stopping_; });
    version = version_;
  }
  auto listed = List(owner);
  listed["cursor"] = static_cast<std::int64_t>(version);
  return listed;
}

Json Host::NextEvents(std::uint64_t reader, const std::string& owner, std::uint64_t cursor,
                      std::chrono::milliseconds timeout) {
  std::vector<Json> picked;
  std::uint64_t latest = 0;
  {
    std::unique_lock lock(state_);
    auto& events = events_[owner];
    events.readers[reader] = cursor;
    // What every reader has seen can go.
    auto seen = cursor;
    for (const auto& [unused, at] : events.readers) {
      (void)unused;
      seen = std::min(seen, at);
    }
    while (!events.kept.empty() && events.kept.front().first <= seen) events.kept.pop_front();
    events.floor = std::max(events.floor, std::min(seen, events.sequence));
    if (cursor == 0 || cursor < events.floor || cursor > events.sequence) {
      // A first call, a reader that fell behind what was kept, or a cursor
      // from another worker: start again from the tabs as they are.
      events.readers[reader] = events.sequence;
      return Json{{"events", Json::array{Json{{"type", "resync"}}}},
                  {"cursor", static_cast<std::int64_t>(events.sequence)}};
    }
    changed_.wait_for(lock, timeout,
                      [&] { return events.sequence > cursor || stopping_ || engine_lost_; });
    for (const auto& [sequence, event] : events.kept)
      if (sequence > cursor) picked.push_back(event);
    latest = events.sequence;
  }
  // A tab.changed carries the tab as it is now, with its title read from
  // the page; several changes to one tab in a reply read as one, where the
  // first was, so a tab still comes before its other events.
  Json::array out;
  std::map<int, std::size_t> described;  // page -> its tab.changed in out
  for (auto& event : picked) {
    if (event.at("type") == Json("tab.changed")) {
      const int page = static_cast<int>(event.at("tab").at("page").as_int());
      if (const auto found = described.find(page); found != described.end()) {
        out[found->second] = std::move(event);
        continue;
      }
      described.emplace(page, out.size());
    }
    out.push_back(std::move(event));
  }
  for (const auto& [page, at] : described) {
    try {
      out[at]["tab"]["title"] = Title(page);
    } catch (...) {
    }
  }
  return Json{{"events", std::move(out)}, {"cursor", static_cast<std::int64_t>(latest)}};
}

void Host::ReaderGone(std::uint64_t reader) {
  std::vector<int> dialogs, person;
  std::vector<std::pair<std::string, int>> unseen;
  {
    std::lock_guard lock(state_);
    for (auto& [owner, events] : events_) {
      (void)owner;
      if (!events.readers.erase(reader) || !events.readers.empty()) continue;
      // With nobody reading, only state is kept: the next reader resyncs.
      events.kept.clear();
      events.floor = events.sequence;
    }
    for (auto& [owner, connections] : prompt_hosts_) {
      if (!connections.erase(reader) || !connections.empty()) continue;
      // The last window that shows this owner's prompts went: its pages go
      // back to default answers, and what they hold is dismissed.
      for (const auto& [id, tab] : tabs_)
        if (tab.owner == owner) {
          dialogs.push_back(id);
          DropPrompts(id, "dismissed", "dialog");
        }
    }
    for (auto open = hosts_.begin(); open != hosts_.end();) {
      if (!open->second.erase(reader) || !open->second.empty()) {
        ++open;
        continue;
      }
      // The owner's last host went: sharing lasts no longer than the hosts
      // that know it, so a later one, which may not, starts without it.
      sharing_.erase(open->first);
      for (const auto& [id, tab] : tabs_)
        if (tab.owner == open->first && (views_.contains(id) || screened_.contains(id)))
          unseen.emplace_back(tab.owner, id);
      open = hosts_.erase(open);
    }
    for (auto& [owner, connections] : person_hosts_) {
      if (!connections.erase(reader) || !connections.empty()) continue;
      // And the default policy answers a person's prompts again.
      for (const auto& [id, tab] : tabs_)
        if (tab.owner == owner) {
          person.push_back(id);
          DropPrompts(id, "dismissed", "person");
        }
    }
  }
  if (!dialogs.empty()) Hold(dialogs, 0, -1);
  if (!person.empty()) Hold(person, -1, 0);
  // A host that went without detaching leaves no view behind: the tab gets its own scale back.
  for (const auto& [owner, page] : unseen) try {
      Detach(owner, page);
    } catch (const std::exception&) {
      // The tab went in between.
    }
}

void Host::PromptHost(std::uint64_t connection, const std::string& owner, bool person) {
  std::vector<int> pages;
  bool dialogs = false, people = false;
  {
    std::lock_guard lock(state_);
    auto& connections = prompt_hosts_[owner];
    dialogs = connections.insert(connection).second && connections.size() == 1;
    if (person && host_events_) {
      auto& hosts = person_hosts_[owner];
      people = hosts.insert(connection).second && hosts.size() == 1;
    }
    if (!dialogs && !people) return;
    for (const auto& [id, tab] : tabs_)
      if (tab.owner == owner) pages.push_back(id);
  }
  Hold(pages, dialogs ? 1 : -1, people ? 1 : -1);
}

bool Host::PersonHost(const std::string& owner) const {
  const auto found = person_hosts_.find(owner);
  return found != person_hosts_.end() && !found->second.empty();
}

void Host::Hold(const std::vector<int>& pages, int dialogs, int person) {
  for (const int page : pages) {
    try {
      if (dialogs >= 0)
        Engine(page, Json{{"command", "dialog"}, {"action", "subscribe"}, {"enabled", dialogs > 0}},
               std::chrono::milliseconds(5000));
      if (person >= 0 && host_events_)
        Engine(page, Json{{"command", "host"}, {"action", "prompts"}, {"enabled", person > 0}},
               std::chrono::milliseconds(5000));
    } catch (...) {
      // A page that closed meanwhile holds nothing.
    }
  }
}

void Host::DropPrompts(int page, const std::string& outcome, const std::string& kinds) {
  for (auto it = prompts_.begin(); it != prompts_.end();) {
    const bool dialog = it->second.kind == "dialog";
    if (it->second.page != page || (kinds == "dialog" && !dialog) ||
        (kinds == "person" && dialog)) {
      ++it;
      continue;
    }
    Emit(it->second.owner,
         Json{{"type", "prompt.closed"},
              {"prompt", it->first},
              {"page", page},
              {"outcome", it->second.outcome.empty() ? outcome : it->second.outcome}});
    it = prompts_.erase(it);
  }
}

Json Host::AnswerPrompt(const std::string& owner, bool host, const std::string& prompt,
                        const Json& answer) {
  if (!answer.is_object()) throw Refused("invalid_request", "An answer is an object");
  if (!prompt.starts_with("dialog:")) {
    Prompt held;
    {
      std::lock_guard lock(state_);
      const auto found = prompts_.find(prompt);
      if (found == prompts_.end() || found->second.owner != owner) {
        for (const auto* kind : {"file:", "permission:", "auth:", "certificate:", "download:"})
          if (found == prompts_.end() && prompt.starts_with(kind))
            throw Refused("prompt_gone", "The prompt was answered or has closed");
        throw Refused("unknown_prompt", "No such prompt");
      }
      if (!host) throw Refused("forbidden", "A person's prompt is answered by a host");
      const bool cancel = answer.contains("cancel") && answer.at("cancel") == Json(true);
      // A download given a path stays open until it is saved there: a
      // cancel meanwhile stops the download, as the person asked.
      if (cancel && found->second.kind == "download" && found->second.outcome == "accepted") {
        if (found->second.cancelling)
          throw Refused("prompt_gone", "The download is already being cancelled");
        found->second.cancelling = true;
        held = found->second;
      } else {
        if (!found->second.outcome.empty())
          throw Refused("prompt_gone", "The prompt was already answered");
        held = found->second;
      }
    }
    if (held.kind == "download" && held.outcome == "accepted") return CancelSaving(prompt, held);
    return AnswerPerson(prompt, std::move(held), answer);
  }
  if (!answer.contains("accept") || !answer.at("accept").is_bool())
    throw Refused("invalid_request", "A dialog's answer has accept: true or false");
  if (answer.contains("text") && !answer.at("text").is_string())
    throw Refused("invalid_request", "text is a string");
  const bool accept = answer.at("accept").as_bool();
  std::string text;
  int page = 0;
  std::string engine_id;
  {
    std::lock_guard lock(state_);
    const auto found = prompts_.find(prompt);
    if (found == prompts_.end()) {
      if (prompt.starts_with("dialog:"))
        throw Refused("prompt_gone", "The prompt was answered or has closed");
      throw Refused("unknown_prompt", "No such prompt");
    }
    auto& held = found->second;
    if (held.owner != owner) throw Refused("unknown_prompt", "No such prompt");
    if (!held.outcome.empty()) throw Refused("prompt_gone", "The prompt was already answered");
    if (!host) {
      const auto tab = tabs_.find(held.page);
      if (tab == tabs_.end() || tab->second.control != Control::agent)
        throw Refused("forbidden", "An agent answers a dialog only on a tab it holds");
    }
    held.outcome = accept ? "accepted" : "dismissed";
    // A prompt dialog answered without text keeps its default value.
    text = answer.contains("text") ? answer.at("text").as_string()
                                   : held.info.at("defaultValue").as_string();
    page = held.page;
    engine_id = held.engine_id;
  }
  try {
    Engine(page, Json{{"command", "dialog"},
                      {"action", "answer"},
                      {"dialogId", engine_id},
                      {"accept", accept},
                      {"promptText", text}});
  } catch (const std::exception& error) {
    std::lock_guard lock(state_);
    if (const auto found = prompts_.find(prompt); found != prompts_.end()) {
      found->second.outcome.clear();
      DropPrompts(page, "closed");
    }
    throw Refused("prompt_gone", error.what());
  }
  return Json{{"answered", true}};
}

// A person's answer, checked here and given to the engine. Nothing in an
// answer is logged, kept or echoed: a password goes to the engine only.
Json Host::AnswerPerson(const std::string& prompt, Prompt held, const Json& answer) {
  const bool cancel = answer.contains("cancel") && answer.at("cancel") == Json(true);
  Json given = Json::object{};
  std::string outcome = cancel ? "dismissed" : "accepted", path;
  const auto string = [&](const char* key) -> const std::string& {
    if (!answer.contains(key) || !answer.at(key).is_string())
      throw Refused("invalid_request", std::string("The answer has ") + key + ", or cancel: true");
    return answer.at(key).as_string();
  };
  if (cancel) {
    given["cancel"] = true;
  } else if (held.kind == "file") {
    if (!answer.contains("paths") || !answer.at("paths").is_array() ||
        answer.at("paths").as_array().empty())
      throw Refused("invalid_request", "A file chooser's answer has paths, or cancel: true");
    const auto mode = held.info.at("mode").as_string();
    if (mode != "openMultiple" && answer.at("paths").as_array().size() > 1)
      throw Refused("invalid_request", "This file chooser takes one path");
    for (const auto& item : answer.at("paths").as_array()) {
      if (!item.is_string()) throw Refused("invalid_request", "Each path is a string");
      if (const auto problem = path_problem(mode, item.as_string()); !problem.empty())
        throw Refused("invalid_path", problem);
    }
    given["paths"] = answer.at("paths");
  } else if (held.kind == "permission") {
    if (!answer.contains("accept") || !answer.at("accept").is_bool())
      throw Refused("invalid_request", "A permission's answer has accept: true or false");
    given["accept"] = answer.at("accept");
    outcome = answer.at("accept").as_bool() ? "accepted" : "dismissed";
  } else if (held.kind == "auth") {
    given["username"] = string("username");
    given["password"] = string("password");
  } else if (held.kind == "certificate") {
    const auto count = held.info.at("certificates").as_array().size();
    if (!answer.contains("index") || !answer.at("index").is_integer() ||
        answer.at("index").as_int() < 0 ||
        static_cast<std::size_t>(answer.at("index").as_int()) >= count)
      throw Refused("invalid_request",
                    "A certificate's answer has the index of one listed, or cancel: true");
    given["index"] = answer.at("index");
  } else if (held.kind == "download") {
    path = string("path");
    if (const auto problem = path_problem("save", path); !problem.empty())
      throw Refused("invalid_path", problem);
  }
  {
    std::lock_guard lock(state_);
    const auto found = prompts_.find(prompt);
    if (found == prompts_.end())
      throw Refused("prompt_gone", "The prompt was answered or has closed");
    if (!found->second.outcome.empty())
      throw Refused("prompt_gone", "The prompt was already answered");
    found->second.outcome = outcome;
  }
  if (held.kind == "download") {
    if (cancel) {
      try {
        Engine(held.page,
               Json{{"command", "download"}, {"action", "cancel"}, {"downloadId", held.engine_id}});
      } catch (...) {
        // It finished or failed first; the person's no still stands.
      }
      std::lock_guard lock(state_);
      if (const auto found = prompts_.find(prompt); found != prompts_.end()) {
        Emit(held.owner, Json{{"type", "prompt.closed"},
                              {"prompt", prompt},
                              {"page", held.page},
                              {"outcome", outcome}});
        prompts_.erase(found);
      }
      return Json{{"answered", true}};
    }
    // Saved once the download completes: prompt.closed says where, or why not.
    std::lock_guard lock(savers_mutex_);
    savers_.emplace_back([this, prompt, page = held.page, download = held.engine_id, path] {
      SaveDownload(prompt, page, download, path);
    });
    return Json{{"answered", true}};
  }
  try {
    Engine(held.page, Json{{"command", "host"},
                           {"action", "answer"},
                           {"prompt", held.engine_id},
                           {"answer", given}});
  } catch (const std::exception& error) {
    std::lock_guard lock(state_);
    if (const auto found = prompts_.find(prompt); found != prompts_.end()) {
      Emit(held.owner, Json{{"type", "prompt.closed"},
                            {"prompt", prompt},
                            {"page", held.page},
                            {"outcome", "closed"}});
      prompts_.erase(found);
    }
    throw Refused("prompt_gone", error.what());
  }
  // The engine's report that it closed carries the outcome to prompt.closed.
  return Json{{"answered", true}};
}

// A cancel of a download whose path the host gave and which is still
// downloading. One that has finished is being saved, or was: the cancel is
// refused and the prompt closes with the save's outcome.
Json Host::CancelSaving(const std::string& prompt, const Prompt& held) {
  // The engine's cancel waits for the download to settle and answers even
  // when it had completed first: its failure says which.
  std::string why;
  try {
    Engine(held.page,
           Json{{"command", "download"}, {"action", "cancel"}, {"downloadId", held.engine_id}});
    const auto failure = Engine(
        held.page,
        Json{{"command", "download"}, {"action", "failure"}, {"downloadId", held.engine_id}});
    if (!failure.is_object() || !failure.contains("failure") || failure.at("failure").is_null())
      why = "The download had completed; it is being saved";
  } catch (const std::exception& error) {
    why = std::string("The download has settled: ") + error.what();
  }
  std::lock_guard lock(state_);
  const auto found = prompts_.find(prompt);
  if (!why.empty()) {
    // Too late: the save goes on, and its end, if it came meanwhile, is sent now.
    if (found != prompts_.end()) {
      found->second.cancelling = false;
      if (found->second.saved.is_object()) {
        Emit(held.owner, std::move(found->second.saved));
        prompts_.erase(found);
      }
    }
    throw Refused("prompt_gone", why);
  }
  // SaveDownload saw the cancelled download fail and left the closing to this.
  if (found != prompts_.end()) {
    Emit(held.owner, Json{{"type", "prompt.closed"},
                          {"prompt", prompt},
                          {"page", held.page},
                          {"outcome", "dismissed"}});
    prompts_.erase(found);
  }
  return Json{{"answered", true}};
}

void Host::SaveDownload(const std::string& prompt, int page, std::string download,
                        std::string path) {
  Json closed{{"type", "prompt.closed"}, {"prompt", prompt}, {"page", page}};
  try {
    // Wait for the download to settle, however long it takes: the engine's
    // wait is a read that ends within its longest command (120 s), so it is
    // asked again until the download finishes or the prompt goes. Then the
    // engine copies the file, once.
    for (;;) {
      try {
        // path waits for it to settle; a failed download is its error.
        Engine(page,
               Json{{"command", "download"},
                    {"action", "path"},
                    {"downloadId", download},
                    {"timeoutMs", 110000}},
               std::chrono::milliseconds(120000));
        break;
      } catch (const suitecut::CommandError& error) {
        if (!error.timed_out) throw;
        std::lock_guard lock(state_);
        if (!prompts_.contains(prompt)) return;  // its tab closed and said so
      }
    }
    Engine(page,
           Json{{"command", "download"},
                {"action", "saveAs"},
                {"downloadId", download},
                {"path", path},
                {"timeoutMs", 120000}},
           std::chrono::milliseconds(125000));
    closed["outcome"] = "accepted";
    closed["path"] = path;
  } catch (const std::exception& error) {
    closed["outcome"] = "failed";
    closed["error"] = error.what();
  }
  std::lock_guard lock(state_);
  const auto found = prompts_.find(prompt);
  if (found == prompts_.end()) return;  // its tab closed and said so
  // A cancel under way says how it ends: dismissed, or this if it was too late.
  if (found->second.cancelling) {
    found->second.saved = std::move(closed);
    return;
  }
  Emit(found->second.owner, std::move(closed));
  prompts_.erase(found);
}

std::string Host::AddGrant(Grant grant) {
  unsigned char bytes[32];
  if (RAND_bytes(bytes, sizeof bytes) != 1) throw Refused("failed", "No randomness for a grant");
  static const char* digits = "0123456789abcdef";
  std::string token;
  for (const auto byte : bytes) {
    token += digits[byte >> 4];
    token += digits[byte & 15];
  }
  std::lock_guard lock(state_);
  grants_[token] = std::move(grant);
  return token;
}

bool Host::Revoke(const std::string& owner, const std::string& token) {
  std::lock_guard lock(state_);
  const auto found = grants_.find(token);
  if (found == grants_.end() || found->second.owner != owner) return false;
  grants_.erase(found);
  return true;
}

std::optional<Host::Grant> Host::GrantFor(const std::string& token) {
  std::lock_guard lock(state_);
  const auto found = grants_.find(token);
  if (found == grants_.end()) return std::nullopt;
  if (found->second.expires && Clock::now() >= *found->second.expires) {
    grants_.erase(found);
    return std::nullopt;
  }
  return found->second;
}

Json Host::List(const std::string& owner, bool look) {
  if (look && sleeps_) {
    std::vector<int> pages;
    {
      std::lock_guard lock(state_);
      for (const auto& [id, tab] : tabs_)
        if (tab.owner == owner) pages.push_back(id);
    }
    LookAtTabs(pages);
  }
  std::vector<std::pair<int, Tab>> owned;
  {
    std::lock_guard lock(state_);
    for (const auto& [id, tab] : tabs_)
      if (tab.owner == owner) owned.emplace_back(id, tab);
  }
  Json::array listed;
  for (const auto& [id, tab] : owned) listed.push_back(TabJson(id, tab, Title(id)));
  std::lock_guard lock(state_);
  return Json{{"tabs", std::move(listed)}, {"cursor", static_cast<std::int64_t>(version_)}};
}

Json Host::Describe(int page) {
  Tab tab;
  {
    std::lock_guard lock(state_);
    const auto found = tabs_.find(page);
    if (found == tabs_.end()) throw Refused("unknown_page", "No such tab");
    tab = found->second;
  }
  return TabJson(page, tab, Title(page));
}

Json Host::TabJson(int page, const Tab& tab, const std::string& title) const {
  Json out{{"page", page},
           {"url", tab.url},
           {"title", title},
           {"control", control_name(tab.control)},
           {"profile", tab.storage.Wire()},
           {"generation", static_cast<std::int64_t>(tab.generation)}};
  // Protocol 1 only; protocol 0 replies leave these out.
  if (tab.opener) out["opener"] = tab.opener;
  if (!tab.popup.is_null()) out["popup"] = tab.popup;
  if (tab.layer) out["sink"] = "remote-layer";
  if (host_events_) {
    out["loading"] = tab.loading;
    out["canGoBack"] = tab.can_go_back;
    out["canGoForward"] = tab.can_go_forward;
    // Only while true or set: older clients ignore unknown fields.
    if (tab.crashed) out["crashed"] = true;
    if (tab.load_error) out["loadError"] = *tab.load_error;
  }
  if (sleeps_) {
    out["audible"] = tab.audible;
    out["capturing"] = tab.capturing;
    out["edited"] = tab.edited;
    out["sleeping"] = tab.sleeping;
  }
  if (mutes_) out["muted"] = tab.muted;
  return out;
}

// Listings read document.title when asked, as protocol 0 always has; a page
// that can't answer has none. Host events' tab.title carries the engine's own
// title instead, which for a page without one may be its URL.
std::string Host::Title(int page) {
  // A sleeping tab has the title it went to sleep with.
  const Peek peek(*this, page);
  if (!peek.awake) {
    std::lock_guard lock(state_);
    const auto found = tabs_.find(page);
    return found != tabs_.end() ? found->second.title : "";
  }
  try {
    const auto reply =
        Engine(page,
               Json{{"command", "devtools"},
                    {"bookkeeping", true},  // listing a tab is no use of its page
                    {"method", "Runtime.evaluate"},
                    {"params", Json{{"expression", "document.title"}, {"returnByValue", true}}}},
               std::chrono::milliseconds(800));
    if (reply.contains("result") && reply.at("result").contains("value") &&
        reply.at("result").at("value").is_string()) {
      const auto title = reply.at("result").at("value").as_string();
      std::lock_guard lock(state_);
      if (const auto found = tabs_.find(page); found != tabs_.end()) found->second.title = title;
      return title;
    }
  } catch (...) {
  }
  return "";
}

// Returns once the new document commits: the load's outcome, its title and
// URL, reach viewers through watch as the engine reports them.
void Host::NavigateEngine(int page, Json fields) {
  // A sleeping tab goes straight where it is sent, as a crashed one does.
  const Use use(*this, page, Wake::none);
  // The engine's navigateFrame returns at commit; its older navigate command
  // waited for the load's end whatever it was asked. Without host events the
  // older command stays, so protocol 0 clients see the original timing and history.
  if (host_events_ && fields.at("command") == Json("navigate")) {
    fields["command"] = "navigateFrame";
    fields["api"] = "page.goto";
  }
  fields["waitUntil"] = "commit";
  // A tab whose renderer died refuses every command until it is recovered.
  // The crash packet may not have reached Pump yet: then the engine's
  // refusal says so first.
  if (!Dead(page)) {
    const auto seen = CrashesSeen(page);
    try {
      Engine(page, fields, std::chrono::milliseconds(30000));
      return;
    } catch (const Refused& refused) {
      if (refused.code != "page_crashed") throw Refused("navigation_failed", refused.what());
    } catch (const std::exception& error) {
      // A page that fails to load still changed; its URL comes from the
      // engine's navigation and loaderror events.
      throw Refused("navigation_failed", error.what());
    }
    MarkCrashed(page, seen);
  }
  // The recovery goes where the person is going, so a page that crashes as
  // it loads is not loaded again on the way out. An engine that can't aim a
  // recovery reloads the page, and the command then runs on it.
  const auto& command = fields.at("command").as_string();
  Json target = Json::object{};
  if (recover_target_ && (command == "navigateFrame" || command == "navigate"))
    target["url"] = fields.at("url");
  else if (recover_target_ && command == "historyBack")
    target["history"] = "back";
  else if (recover_target_ && command == "historyForward")
    target["history"] = "forward";
  const bool done = command == "reload" || !target.as_object().empty();
  // A recovery that another navigation made first leaves this one to run,
  // unless the person has stopped the tab since.
  if (RecoverEngine(page, std::move(target), "commit", use.stops()) && done) return;
  try {
    suitecut::Request request;
    {
      std::lock_guard lock(state_);
      RefuseStoppedLocked(page, use.stops());
      request = Submit(page, std::move(fields), std::chrono::milliseconds(30000));
    }
    Answer(request);
  } catch (const Refused& refused) {
    if (refused.code == "page_crashed")
      throw Refused("navigation_failed", "The page crashed again before it could navigate");
    throw Refused("navigation_failed", refused.what());
  } catch (const std::exception& error) {
    throw Refused("navigation_failed", error.what());
  }
}

bool Host::Crashed(int page) const {
  std::lock_guard lock(state_);
  const auto found = tabs_.find(page);
  return found != tabs_.end() && found->second.crashed;
}

bool Host::Dead(int page) const {
  std::lock_guard lock(state_);
  const auto found = tabs_.find(page);
  return found != tabs_.end() && (found->second.crashed || found->second.sleeping);
}

std::uint64_t Host::CrashesSeen(int page) const {
  std::lock_guard lock(state_);
  const auto found = tabs_.find(page);
  return found != tabs_.end() ? found->second.crashes : 0;
}

void Host::MarkCrashed(int page, std::uint64_t seen) {
  std::lock_guard lock(state_);
  const auto found = tabs_.find(page);
  // Once Pump has read the crash, its packets say whether the tab is still
  // crashed: a recovery may already have come after it.
  if (found != tabs_.end() && found->second.crashes == seen) CrashedLocked(page, found->second);
}

void Host::CrashedLocked(int page, Tab& tab) {
  if (tab.crashed) return;
  tab.crashed = true;
  // Whatever was loading stopped with the renderer.
  const bool was_loading = tab.loading;
  tab.loading = false;
  Changed();
  EmitTab(page, tab);
  if (was_loading) {
    Emit(tab.owner, Json{{"type", "tab.loading"},
                         {"page", page},
                         {"loading", false},
                         {"progress", tab.progress},
                         {"canGoBack", tab.can_go_back},
                         {"canGoForward", tab.can_go_forward}});
  }
}

void Host::RefuseStoppedLocked(int page, std::uint64_t stops) const {
  const auto found = tabs_.find(page);
  if (found != tabs_.end() && found->second.stops != stops)
    throw Refused("navigation_failed", kLoadStopped);
}

std::optional<Json> Host::RecoverEngine(int page, Json fields, const std::string& wait,
                                        std::uint64_t stops) {
  // One that says where to go takes over a recovery under way, whose callers
  // then get the page it goes to. An engine without sleep would refuse it, so
  // there it waits, as one without a target always does. A call that waited
  // finds the tab live, and its own command runs.
  const bool takes_over = sleeps_ && !fields.as_object().empty();
  fields["command"] = "recoverPage";
  fields["waitUntil"] = wait;
  struct Counted {
    Host& host;
    int page;
    bool counted = false;
    ~Counted() {
      if (!counted) return;
      std::lock_guard lock(host.state_);
      if (const auto found = host.tabs_.find(page); found != host.tabs_.end())
        --found->second.recovering;
      host.changed_.notify_all();
    }
  } counted{*this, page};
  bool asleep = false;
  std::optional<Json> reply;
  try {
    suitecut::Request request;
    {
      std::unique_lock lock(state_);
      if (!takes_over)
        changed_.wait(lock, [&] {
          const auto found = tabs_.find(page);
          if (found == tabs_.end() || !found->second.recovering) return true;
          // Live already, though a recovery's caller still waits for its load.
          return sleeps_ && !found->second.crashed && !found->second.sleeping;
        });
      const auto found = tabs_.find(page);
      if (found == tabs_.end() || !(found->second.crashed || found->second.sleeping))
        return std::nullopt;
      // A stop ends the calls that had yet to ask the engine, too.
      RefuseStoppedLocked(page, stops);
      asleep = found->second.sleeping;
      ++found->second.recovering;
      counted.counted = true;
      // Sent before state_ is let go, so that a stop which sees it counted
      // reaches the engine after it.
      request = Submit(page, std::move(fields), std::chrono::milliseconds(30000));
    }
    reply = Answer(request);
  } catch (const Refused& refused) {
    // The renderer died again while the recovery loaded.
    if (refused.code == "page_crashed")
      throw Refused("navigation_failed",
                    asleep ? "The page crashed while the tab was waking"
                           : "The page crashed again while the tab was recovering");
    throw Refused("navigation_failed", refused.what());
  } catch (const std::exception& error) {
    const std::string message = error.what();
    if (message.find(kRecoveryStopped) != std::string::npos)
      throw Refused("navigation_failed", kLoadStopped);
    // Another navigation recovered it first: it is live again, and this
    // one's command still has to run.
    if (message.find(kRecoveryNotNeeded) == std::string::npos)
      throw Refused("navigation_failed", (asleep ? "The sleeping page could not be loaded again: "
                                                 : "The crashed page could not be recovered: ") +
                                             message);
  }
  // The engine sends pagerecovered before it answers. Pump marks the tab
  // live when it reads it, after any crash packet still queued before it,
  // so the tab never shows live and then crashed again.
  std::unique_lock lock(state_);
  const auto live = [&] {
    const auto found = tabs_.find(page);
    return found == tabs_.end() || !(found->second.crashed || found->second.sleeping);
  };
  if (!changed_.wait_for(lock, kRecoveredWait, live)) {
    auto& tab = tabs_.at(page);  // live() is false only while the tab is open
    tab.crashed = tab.sleeping = false;
    tab.load_error.reset();
    Changed();
    EmitTab(page, tab);
  }
  // Whether hosts show its prompts may have changed while it slept, when the
  // engine took no word of it.
  if (const auto found = tabs_.find(page); asleep && found != tabs_.end()) {
    const auto& owner = found->second.owner;
    const auto hosts = prompt_hosts_.find(owner);
    const bool dialogs = hosts != prompt_hosts_.end() && !hosts->second.empty();
    const bool person = PersonHost(owner);
    lock.unlock();
    Hold({page}, dialogs, person);
  }
  return reply;
}

Host::Use::Use(Host& host, int page, Wake wake) : host_(host), page_(page) {
  bool asleep = false;
  std::chrono::milliseconds load{0};
  {
    std::unique_lock lock(host_.state_);
    host_.changed_.wait(lock, [&] {
      const auto found = host_.tabs_.find(page_);
      return found == host_.tabs_.end() || !found->second.settling;
    });
    const auto found = host_.tabs_.find(page_);
    if (found == host_.tabs_.end()) return;
    ++found->second.uses;
    stops_ = found->second.stops;
    asleep = found->second.sleeping;
    load = found->second.wake;
  }
  if (!asleep || wake == Wake::none) return;
  try {
    host_.RecoverEngine(page_, Json::object{}, "commit", stops_);
  } catch (...) {
    Release();
    throw;
  }
  if (wake != Wake::loaded || !load.count()) return;
  try {
    host_.Engine(
        page_,
        Json{{"command", "waitLoadState"}, {"waitUntil", "load"}, {"api", "page.waitForLoadState"}},
        load);
  } catch (const std::exception&) {
    // Still loading, stopped by a dialog, or gone: the call says what it finds.
  }
}
Host::Use::~Use() { Release(); }
void Host::Use::Release() {
  std::lock_guard lock(host_.state_);
  const auto found = host_.tabs_.find(page_);
  if (found != host_.tabs_.end() && found->second.uses > 0) --found->second.uses;
}

Host::Peek::Peek(Host& host, int page) : host(host), page(page) {
  std::lock_guard lock(host.state_);
  const auto found = host.tabs_.find(page);
  if (found == host.tabs_.end() || found->second.settling || found->second.sleeping) return;
  ++found->second.peeks;
  awake = true;
}
Host::Peek::~Peek() {
  if (!awake) return;
  std::lock_guard lock(host.state_);
  if (const auto found = host.tabs_.find(page); found != host.tabs_.end()) --found->second.peeks;
  host.changed_.notify_all();
}

void Host::LookAtTabs(const std::vector<int>& pages) {
  struct Asked {
    std::unique_ptr<Peek> peek;
    suitecut::Request request;
  };
  std::vector<Asked> asked;
  const std::chrono::milliseconds wait(800);
  for (const int page : pages) {
    auto peek = std::make_unique<Peek>(*this, page);
    if (!peek->awake || Crashed(page)) continue;
    try {
      auto request = transport_->submit_json(
          Json{{"command", "host"}, {"action", "activity"}, {"pageId", page}}, wait);
      asked.push_back({std::move(peek), std::move(request)});
    } catch (const std::exception&) {
      // Closing, or the engine went: the listing has what was known.
    }
  }
  for (auto& [peek, request] : asked) try {
      const auto packet = request.result.get();
      const auto header = Json::parse(packet.header);
      if (header.at("ok") != Json(true)) continue;
      const auto activity = Json::parse(std::string(packet.payload.begin(), packet.payload.end()));
      std::lock_guard lock(state_);
      const auto found = tabs_.find(peek->page);
      if (found == tabs_.end() || !ActivityLocked(found->second, activity)) continue;
      Changed();
      EmitTab(peek->page, found->second);
    } catch (const std::exception&) {
      // A page that does not answer keeps what was known of it.
    }
}

bool Host::ActivityLocked(Tab& tab, const Json& activity) {
  const auto before = std::tuple(tab.audible, tab.capturing, tab.edited);
  tab.audible = activity.at("audible").as_bool();
  tab.capturing = activity.at("capturing").as_bool();
  tab.edited = activity.at("edited").as_bool();
  return before != std::tuple(tab.audible, tab.capturing, tab.edited);
}

void Host::SleptLocked(int page, Tab& tab) {
  if (tab.sleeping) return;
  tab.sleeping = true;
  tab.loading = false;
  tab.audible = tab.capturing = tab.edited = false;
  Changed();
  EmitTab(page, tab);
}

Json Host::Mute(const std::string& owner, int page, bool muted) {
  if (!mutes_) throw Refused("unsupported", "This engine can't mute a tab");
  {
    std::lock_guard lock(state_);
    (void)Owned(owner, page);
  }
  // No Use: a tab that sleeps stays asleep, and is as quiet once it wakes.
  Engine(page, Json{{"command", "host"}, {"action", "mute"}, {"muted", muted}});
  {
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    if (tab.muted != muted) {
      tab.muted = muted;
      Changed();
      EmitTab(page, tab);
    }
  }
  return Describe(page);
}

Json Host::Sleep(const std::string& owner, int page, Json rules) {
  if (!sleeps_) throw Refused("unsupported", "This engine can't put a tab to sleep");
  const auto busy = [](const std::string& why) {
    return Refused("busy", "The tab stays awake: " + why);
  };
  bool adopted = true;
  {
    std::lock_guard lock(state_);
    adopted = Owned(owner, page).adopted;
  }
  if (!adopted) {
    // The owner's driver takes a popup's handle while the popup is live.
    auto& agent = AgentOf(owner);
    std::unique_lock calls(agent.mutex, std::try_to_lock);
    if (!calls) throw busy("an agent is at work");
    if (!agent.driver) throw Refused("engine_exited", "The shared browser is closing");
    SyncPages(owner, agent);
  }
  bool asleep = false;
  {
    std::unique_lock lock(state_);
    const bool quiet = changed_.wait_for(lock, std::chrono::seconds(2), [&] {
      const auto found = tabs_.find(page);
      return found == tabs_.end() || (!found->second.peeks && !found->second.settling);
    });
    auto& tab = Owned(owner, page);
    asleep = tab.sleeping;
    if (!asleep) {
      if (!quiet || tab.uses) throw busy("something is using it");
      if (views_.contains(page)) throw busy("a view shows it");
      if (tab.crashed || tab.recovering) throw busy("its page crashed");
      if (tab.loading) throw busy("it is loading");
      if (tab.load_error) throw busy("its last load failed");
      for (const auto& [id, prompt] : prompts_) {
        (void)id;
        if (prompt.page == page) throw busy("a question is open in it");
      }
      // From here a use of the tab waits for the answer.
      tab.settling = true;
    }
  }
  if (asleep) return Describe(page);
  {
    struct Settled {
      Host& host;
      int page;
      ~Settled() {
        std::lock_guard lock(host.state_);
        if (const auto found = host.tabs_.find(page); found != host.tabs_.end())
          found->second.settling = false;
        host.changed_.notify_all();
      }
    } settled{*this, page};
    std::chrono::milliseconds wake = Tab{}.wake, limit(10000);
    if (rules.contains("wakeMs"))
      wake = std::min(kLongestCommand, std::chrono::milliseconds(rules.at("wakeMs").as_int()));
    // The page's own time to leave comes on top of what the engine takes.
    if (rules.contains("leaveMs")) {
      const auto leave = std::min(kLongestCommand - limit,
                                  std::chrono::milliseconds(rules.at("leaveMs").as_int()));
      rules["leaveMs"] = static_cast<std::int64_t>(leave.count());
      limit += leave;
    }
    rules.as_object().erase("wakeMs");
    rules["command"] = "host";
    rules["action"] = "sleep";
    Json reply;
    try {
      reply = Engine(page, std::move(rules), limit);
    } catch (const Refused&) {
      throw;
    } catch (const std::exception& error) {
      throw busy(std::string("the engine could not tell what it holds: ") + error.what());
    }
    if (reply.at("sleeping") != Json(true)) throw busy(reply.at("reason").as_string());
    std::lock_guard lock(state_);
    auto& tab = Owned(owner, page);
    tab.title = reply.at("title").as_string();
    tab.wake = wake;
    // The engine's own word of it, a host event, comes through Pump.
    SleptLocked(page, tab);
  }
  return Describe(page);
}

Json Host::Engine(int page, Json fields, std::chrono::milliseconds timeout) {
  auto request = Submit(page, std::move(fields), timeout);
  return Answer(request);
}

suitecut::Request Host::Submit(int page, Json fields, std::chrono::milliseconds timeout) {
  fields["pageId"] = page;
  return transport_->submit_json(std::move(fields), timeout);
}

Json Host::Answer(suitecut::Request& request) {
  const auto packet = request.result.get();
  const auto header = Json::parse(packet.header);
  if (header.contains("ok") && header.at("ok").is_bool() && !header.at("ok").as_bool())
    EngineRefused(header);
  if (packet.payload.empty()) return Json::object{};
  return Json::parse(std::string(packet.payload.begin(), packet.payload.end()));
}

Tab& Host::Owned(const std::string& owner, int page) {
  const auto found = tabs_.find(page);
  if (found == tabs_.end() || found->second.owner != owner)
    throw Refused("unknown_page", "No such tab");
  return found->second;
}

void Host::Changed() {
  ++version_;
  changed_.notify_all();
}

void Host::Emit(const std::string& owner, Json event) {
  auto& events = events_[owner];
  ++events.sequence;
  if (events.readers.empty())
    events.floor = events.sequence;
  else
    events.kept.emplace_back(events.sequence, std::move(event));
  changed_.notify_all();
}

void Host::EmitTab(int page, const Tab& tab) {
  Emit(tab.owner, Json{{"type", "tab.changed"}, {"tab", TabJson(page, tab, "")}});
}

void Host::SyncPages(const std::string& owner, OwnerAgent& agent) {
  std::vector<int> pending, gone;
  {
    std::lock_guard lock(state_);
    if (const auto found = gone_.find(owner); found != gone_.end()) {
      gone = std::move(found->second);
      gone_.erase(found);
    }
    for (auto& [id, tab] : tabs_)
      if (!tab.adopted && tab.owner == owner) {
        pending.push_back(id);
        tab.adopted = true;
      }
  }
  // Popups are adopted before closed pages are forgotten: an incognito page
  // that opened a popup and then closed is what keeps the popup's context
  // open, until the popup is counted in it.
  for (const int id : pending) {
    try {
      int opener = 0;
      {
        std::lock_guard lock(state_);
        if (const auto found = tabs_.find(id); found != tabs_.end()) opener = found->second.opener;
      }
      Json adopt{{"action", "adopt"}, {"pageId", id}};
      if (opener) adopt["opener"] = opener;
      agent.driver->call("pages", adopt);
    } catch (...) {
      std::lock_guard lock(state_);
      if (tabs_.erase(id)) {
        views_.erase(id);
        layer_views_attached_.erase(id);
        scales_.erase(id);
        Changed();
        Emit(owner, Json{{"type", "tab.closed"}, {"page", id}});
      }
    }
  }
  for (const int id : gone) agent.driver->forget_page(id);
}

// Engine events that change tabs: navigations, popups and closed pages.
// Every other event is read and dropped here, so the bounded event queue
// never fills.
void Host::Pump() {
  while (!stopping_) {
    std::optional<Packet> packet;
    try {
      packet = transport_->poll(std::chrono::milliseconds(250));
    } catch (...) {
      std::lock_guard lock(state_);
      engine_lost_ = true;
      stopping_ = true;
      for (auto& [owner, events] : events_) {
        (void)events;
        Emit(owner, Json{{"type", "engine.exited"}});
      }
      Changed();
      return;
    }
    if (!packet) continue;
    std::vector<int> hold, hold_person;                 // popups whose prompts a host should see
    std::optional<std::pair<int, std::string>> policy;  // a held request the default policy answers
    try {
      const auto header = Json::parse(packet->header);
      const auto type = header.at("type").as_string();
      if ((type == "host" || type == "dialog") && header.contains("pageId") &&
          !packet->payload.empty()) {
        const int page = static_cast<int>(header.at("pageId").as_int());
        const auto body = Json::parse(std::string(packet->payload.begin(), packet->payload.end()));
        std::lock_guard lock(state_);
        if (type == "host") {
          if (auto held = HostPacket(page, body)) policy.emplace(page, std::move(*held));
        } else {
          DialogPacket(page, body);
        }
      } else if (type == "download" && !packet->payload.empty()) {
        const auto body = Json::parse(std::string(packet->payload.begin(), packet->payload.end()));
        if (!body.contains("pageId") || !body.at("pageId").is_integer()) continue;
        std::lock_guard lock(state_);
        DownloadPacket(static_cast<int>(body.at("pageId").as_int()), body);
      } else if (type == "navigation" && header.contains("pageId")) {
        const int page = static_cast<int>(header.at("pageId").as_int());
        std::lock_guard lock(state_);
        if (auto found = tabs_.find(page); found != tabs_.end()) {
          // A main-frame commit: a new document, so the last load's failure
          // is over. (A failed load's error page sends none.)
          found->second.url = header.at("url").as_string();
          found->second.load_error.reset();
          Changed();
          EmitTab(page, found->second);
        }
      } else if ((type == "pagecrash" || type == "pagerecovered") && header.contains("pageId")) {
        // The page's renderer died, or a recovery reloaded it. A crashed
        // tab stays open, showing nothing live, until tabs.navigate
        // recovers it.
        const int page = static_cast<int>(header.at("pageId").as_int());
        std::lock_guard lock(state_);
        if (auto found = tabs_.find(page); found != tabs_.end()) {
          auto& tab = found->second;
          if (type == "pagecrash") {
            ++tab.crashes;
            CrashedLocked(page, tab);
          } else if (tab.crashed || tab.sleeping || tab.load_error) {
            tab.crashed = tab.sleeping = false;
            tab.load_error.reset();
            Changed();
            EmitTab(page, tab);
          }
        }
      } else if (type == "context" && !packet->payload.empty()) {
        const auto event = Json::parse(std::string(packet->payload.begin(), packet->payload.end()));
        const auto name = event.at("event").as_string();
        if (!event.contains("pageId")) continue;
        const int page = static_cast<int>(event.at("pageId").as_int());
        std::lock_guard lock(state_);
        if (name == "page-created" && event.contains("openerId")) {
          const int opener = static_cast<int>(event.at("openerId").as_int());
          const auto found = tabs_.find(opener);
          if (found == tabs_.end() || tabs_.contains(page)) continue;
          // A popup belongs to its opener's owner, and to whoever was
          // driving the opener when it opened.
          Tab tab;
          tab.owner = found->second.owner;
          tab.storage = found->second.storage;
          tab.control = found->second.control;
          tab.adopted = false;
          tab.opener = opener;
          if (event.contains("popup") && event.at("popup").is_object())
            tab.popup = event.at("popup");
          // The engine gives a popup its opener's display.
          if (screened_.contains(opener)) screened_.insert(page);
          // The engine opens a layer page's popups as layer pages.
          tab.layer = found->second.layer;
          const auto& placed = tabs_.emplace(page, std::move(tab)).first->second;
          Changed();
          EmitTab(page, placed);
          const auto hosts = prompt_hosts_.find(placed.owner);
          if (hosts != prompt_hosts_.end() && !hosts->second.empty()) hold.push_back(page);
          if (PersonHost(placed.owner)) hold_person.push_back(page);
        } else if (name == "page-closed") {
          if (const auto found = tabs_.find(page); found != tabs_.end()) {
            const auto owner = found->second.owner;
            if (found->second.adopted) gone_[owner].push_back(page);
            tabs_.erase(found);
            views_.erase(page);
            layer_views_attached_.erase(page);
            screened_.erase(page);
            scales_.erase(page);
            DropPrompts(page, "closed");
            Changed();
            Emit(owner, Json{{"type", "tab.closed"}, {"page", page}});
          }
        }
      }
    } catch (...) {
      // A malformed or unexpected event changes no tab.
    }
    if (!hold.empty()) Hold(hold, 1, -1);
    if (!hold_person.empty()) Hold(hold_person, -1, 1);
    if (policy) {
      try {
        Engine(policy->first, Json{{"command", "host"},
                                   {"action", "answer"},
                                   {"prompt", policy->second},
                                   {"answer", Json{{"policy", true}}}});
      } catch (...) {
        // It went first.
      }
    }
  }
}

// With state_ held. Loading, progress and titles update the tab; cursors and
// IME ranges go to the owner's windows as they come; a person's prompts
// become prompts.
std::optional<std::string> Host::HostPacket(int page, const Json& event) {
  if (!event.contains("event") || !event.at("event").is_string()) return std::nullopt;
  const auto found = tabs_.find(page);
  if (event.at("event") == Json("prompt") && event.contains("id") && event.at("id").is_string() &&
      event.contains("kind") && event.at("kind").is_string()) {
    const auto& engine_id = event.at("id").as_string();
    const auto& kind = event.at("kind").as_string();
    const auto id = kind + ":" + std::to_string(page) + ":" + engine_id;
    const auto state = event.contains("state") && event.at("state").is_string()
                           ? event.at("state").as_string()
                           : "";
    if (state == "opened") {
      // Not a tab of an owner with a host, or an agent's tab where its own
      // credentials answer: the default policy, with no prompt.
      if (found == tabs_.end() || !PersonHost(found->second.owner)) return engine_id;
      if (kind == "auth" && found->second.control == Control::agent &&
          event.contains("agentCredentials") && event.at("agentCredentials") == Json(true))
        return engine_id;
      Prompt prompt;
      prompt.owner = found->second.owner;
      prompt.page = page;
      prompt.kind = kind;
      prompt.engine_id = engine_id;
      prompt.info = Json{{"id", id}, {"page", page}, {"kind", kind}};
      for (const auto& [key, value] : event.as_object())
        if (key != "id" && key != "kind" && key != "state" && key != "event" &&
            key != "agentCredentials")
          prompt.info[key] = value;
      Emit(prompt.owner, Json{{"type", "prompt.opened"}, {"prompt", prompt.info}});
      prompts_[id] = std::move(prompt);
    } else if (state == "closed") {
      const auto held = prompts_.find(id);
      if (held == prompts_.end()) return std::nullopt;
      const auto reason = event.contains("reason") && event.at("reason").is_string()
                              ? event.at("reason").as_string()
                              : "";
      const auto outcome = !held->second.outcome.empty() ? held->second.outcome
                           : reason == "policy"          ? std::string("dismissed")
                                                         : std::string("closed");
      Emit(held->second.owner,
           Json{{"type", "prompt.closed"}, {"prompt", id}, {"page", page}, {"outcome", outcome}});
      prompts_.erase(held);
    }
    return std::nullopt;
  }
  if (found == tabs_.end()) return std::nullopt;
  auto& tab = found->second;
  const auto& name = event.at("event").as_string();
  auto loading = [&] {
    return Json{{"type", "tab.loading"},        {"page", page},
                {"loading", tab.loading},       {"progress", tab.progress},
                {"canGoBack", tab.can_go_back}, {"canGoForward", tab.can_go_forward}};
  };
  if (name == "loading") {
    tab.loading = event.at("loading").as_bool();
    tab.can_go_back = event.at("canGoBack").as_bool();
    tab.can_go_forward = event.at("canGoForward").as_bool();
    if (tab.loading) tab.progress = 0;
    Emit(tab.owner, loading());
  } else if (name == "progress") {
    tab.progress = event.at("progress").as_double();
    Emit(tab.owner, loading());
  } else if (name == "title") {
    Emit(tab.owner, Json{{"type", "tab.title"}, {"page", page}, {"title", event.at("title")}});
  } else if (name == "loaderror") {
    // A failed main-frame load (never an abort): the host shows an error
    // page until the next commit. Chromium's error page stands at the URL
    // that failed, though the engine reports no commit for it, so the tab's
    // URL is that one, as an address bar shows it.
    const auto code = event.contains("code") && event.at("code").is_integer()
                          ? event.at("code").as_int()
                          : std::int64_t{-2};  // net::ERR_FAILED
    const auto url = event.contains("url") && event.at("url").is_string()
                         ? event.at("url").as_string()
                         : std::string();
    tab.load_error = Json{{"code", code},
                          {"name", event.contains("name") && event.at("name").is_string() &&
                                           !event.at("name").as_string().empty()
                                       ? event.at("name")
                                       : Json(std::to_string(code))},
                          {"url", url}};
    // For a refused certificate, which one, for which origin, and whether the
    // host may accept it.
    for (const auto* key : {"origin", "certificate", "acceptable"})
      if (event.contains(key)) (*tab.load_error)[key] = event.at(key);
    if (!url.empty()) tab.url = url;
    Changed();
    EmitTab(page, tab);
  } else if (name == "certificate") {
    tab.certificate = Json{{"origin", event.at("origin")},
                           {"certificate", event.at("certificate")},
                           {"connection", event.at("connection")}};
    auto out = tab.certificate;
    out["type"] = "tab.certificate";
    out["page"] = page;
    Emit(tab.owner, std::move(out));
  } else if (name == "activity") {
    if (ActivityLocked(tab, event)) {
      Changed();
      EmitTab(page, tab);
    }
  } else if (name == "sleeping") {
    SleptLocked(page, tab);
  } else if (name == "cursor") {
    Json out{{"type", "view.cursor"}, {"view", page}, {"cursor", event.at("cursor")}};
    for (const auto* key : {"hotspotX", "hotspotY", "width", "height"})
      if (event.contains(key)) out[key] = event.at(key);
    Emit(tab.owner, std::move(out));
  } else if (name == "ime") {
    Emit(tab.owner, Json{{"type", "view.ime"},
                         {"view", page},
                         {"range", event.at("range")},
                         {"bounds", event.at("bounds")}});
  } else if (name == "find" || name == "menu") {
    // Find results, and the page's context menus and select popups for a
    // view that shows them: the engine's fields as they are.
    Json out{{"type", name == "find" ? "view.find" : "view.menu"}, {"view", page}};
    for (const auto& [key, value] : event.as_object())
      if (key != "event") out[key] = value;
    Emit(tab.owner, std::move(out));
  }
  return std::nullopt;
}

// With state_ held. A download that starts on a tab the agent does not hold,
// for an owner with a host, asks where to save it. The policy has already
// started it into the profile's download directory; an answer copies it from
// there once it completes, or cancels it.
void Host::DownloadPacket(int page, const Json& download) {
  if (!host_events_ || download.at("event") != Json("created") || !download.contains("id") ||
      !download.at("id").is_string())
    return;
  if (download.contains("failure") && download.at("failure").is_string())
    return;  // it never started
  const auto found = tabs_.find(page);
  if (found == tabs_.end() || found->second.control == Control::agent ||
      !PersonHost(found->second.owner))
    return;
  const auto id = "download:" + std::to_string(page) + ":" + std::to_string(++download_prompts_);
  Prompt prompt;
  prompt.owner = found->second.owner;
  prompt.page = page;
  prompt.kind = "download";
  prompt.engine_id = download.at("id").as_string();
  auto text = [&](const char* key) {
    return download.contains(key) && download.at(key).is_string() ? download.at(key).as_string()
                                                                  : std::string();
  };
  prompt.info = Json{{"id", id},
                     {"page", page},
                     {"kind", "download"},
                     {"url", text("url")},
                     {"suggestedName", text("suggestedFilename")},
                     {"mimeType", text("mimeType")}};
  if (download.contains("totalBytes") && download.at("totalBytes").is_number())
    prompt.info["totalBytes"] = download.at("totalBytes");
  Emit(prompt.owner, Json{{"type", "prompt.opened"}, {"prompt", prompt.info}});
  prompts_[id] = std::move(prompt);
}

// With state_ held. The engine's held dialogs become prompts.
void Host::DialogPacket(int page, const Json& dialog) {
  const auto found = tabs_.find(page);
  if (found == tabs_.end() || !dialog.contains("id") || !dialog.at("id").is_string()) return;
  const auto id = "dialog:" + std::to_string(page) + ":" + dialog.at("id").as_string();
  const auto state = dialog.contains("state") && dialog.at("state").is_string()
                         ? dialog.at("state").as_string()
                         : "";
  if (state == "opened") {
    auto text = [&](const char* key) {
      return dialog.contains(key) && dialog.at(key).is_string() ? dialog.at(key).as_string()
                                                                : std::string();
    };
    Prompt prompt;
    prompt.owner = found->second.owner;
    prompt.page = page;
    prompt.kind = "dialog";
    prompt.engine_id = dialog.at("id").as_string();
    prompt.info = Json{{"id", id},
                       {"page", page},
                       {"kind", "dialog"},
                       {"dialog", text("type")},
                       {"message", text("message")},
                       {"defaultValue", text("defaultValue")},
                       {"url", text("url")},
                       {"deadlineMs", 30000}};  // the engine's, dialog_controls.h
    Emit(prompt.owner, Json{{"type", "prompt.opened"}, {"prompt", prompt.info}});
    prompts_[id] = std::move(prompt);
  } else if (state == "closed") {
    const auto held = prompts_.find(id);
    if (held == prompts_.end()) return;
    // Unanswered, it closed at the engine's deadline, or a navigation reset it.
    const bool reset = dialog.contains("reason") && dialog.at("reason") == Json("reset");
    Emit(held->second.owner, Json{{"type", "prompt.closed"},
                                  {"prompt", id},
                                  {"page", page},
                                  {"outcome", !held->second.outcome.empty() ? held->second.outcome
                                              : reset                       ? "closed"
                                                                            : "timeout"}});
    prompts_.erase(held);
  }
}

}  // namespace suitecut::session
