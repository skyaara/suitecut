// SPDX-License-Identifier: MIT
// Real-engine host events through suitecut/embed.h (Linux and macOS, headless).
// Starts its own session on a SuiteCut runtime as a host that answers prompts,
// and checks against a local page: loading state and titles, stopping a slow
// load, JavaScript dialogs answered as prompts (and closed by a navigation),
// the cursor over different elements, IME composition and edit commands, a
// popup's opener, and a person's prompts: a file chooser, permission requests,
// an HTTP login and where to save a download. Then renderer crashes
// (crashed; recovered by a reload, a URL, going back and an agent's
// navigate; refused calls; another tab, the engine and the session carry
// on; a crashed tab closes) and a failed load (loadError at the failed URL,
// cleared by the next commit; a recovery whose load fails). Then certificates:
// a loopback https server's is refused until the host accepts it, for its
// origin alone, and the page's own is reported. Then sleeping: a tab where
// something was typed, changed, guarded, playing or left part way stays awake;
// a plain one's renderer ends without a crash report, and the tab wakes with
// its history and its scroll position. No frames are needed: the view is
// input-only.
//
// usage: suitecut-native-cef_host_events RUNTIME ARTIFACTS
//   RUNTIME   SuiteCut.app, a directory holding suitecut-browser and
//             suitecut-session, or the suitecut-browser inside one of those
//   ARTIFACTS directory for results.json
//
// The session's name, folder and profile are its own and removed afterwards.
#include "suitecut/embed.h"
#include "suitecut/json.hpp"
#include "posix_fixture.hpp"
#include "tls_server.hpp"

#include <cerrno>
#include <arpa/inet.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using suitecut::Json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {
// Fixed layout in CSS pixels, so the pointer can find each element.
const char kPage[] =
    "<!doctype html><meta charset=utf-8><title>Host events</title><style>"
    "html,body{margin:0}#box{position:absolute;left:20px;top:20px;width:300px;height:40px}"
    "#pop{position:absolute;left:20px;top:100px;width:200px;height:40px;display:block}"
    "#busy{position:absolute;left:20px;top:180px;width:200px;height:40px;cursor:wait}"
    "</style><input id=box autocomplete=off><a id=pop href=/page?popup target=_blank>popup</a><div "
    "id=busy></div>"
    "<script>setTimeout(()=>{document.title='Changed'},300);window.left=0;window.downs=[];"
    "document.documentElement.addEventListener('mouseleave',()=>{window.left++});"
    "addEventListener('mousedown',e=>{downs.push(e.shiftKey?'shift':'plain')})</script>";

const char kTall[] =
    "<!doctype html><meta charset=utf-8><title>Tall</title><style>html,body{margin:0}"
    "div{height:4000px}</style><div></div>";

const char kFiles[] =
    "<!doctype html><meta charset=utf-8><title>Files</title><style>html,body{margin:0}"
    "#f{position:absolute;left:20px;top:20px;width:300px;height:40px}</style><input id=f type=file>"
    "<script>f.onchange=()=>{document.title='files:'+[...f.files].map(x=>x.name).join(',')};"
    "f.oncancel=()=>{document.title='files:cancel'}</script>";
const char kLogin[] = "YW5uOnB3LWJveC00NDE3LXVubG9nZ2Vk";  // ann:pw-box-4417-unlogged
const char kPassword[] = "pw-box-4417-unlogged";
// /auth-agent (realm Agent) takes bob:pw-agent-5521, /auth-retry (realm
// Retry) carl:pw-retry-7730: realms of their own, so Chromium's auth cache for
// Box does not answer them.
const char kAgentLogin[] = "Ym9iOnB3LWFnZW50LTU1MjE=";
const char kRetryLogin[] = "Y2FybDpwdy1yZXRyeS03NzMw";

// Serves the page; /stall, a page whose image is /slow; and /slow, headers
// and then nothing for a long while. So /stall commits at once but stays
// loading until it is stopped. /files has a file input; /auth asks for a
// Basic login until it gets kLogin; /download is an attachment.
class PageServer {
 public:
  PageServer() {
    socket_ = suitecut_test::socket();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (socket_ < 0 || ::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof address) ||
        ::listen(socket_, 16))
      throw std::runtime_error("Cannot start the page server");
    socklen_t size = sizeof address;
    if (::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &size))
      throw std::runtime_error("Cannot read the port");
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Serve(); });
  }
  ~PageServer() {
    stopped_ = true;
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    for (auto& client : clients_)
      if (client.joinable()) client.join();
    if (socket_ >= 0) ::close(socket_);
  }
  std::string Url(const std::string& path) const {
    return "http://127.0.0.1:" + std::to_string(port_) + path;
  }

 private:
  static void Send(int client, const std::string& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto wrote =
          ::send(client, data.data() + offset, data.size() - offset, MSG_NOSIGNAL_OR_ZERO);
      if (wrote <= 0) return;
      offset += static_cast<std::size_t>(wrote);
    }
  }
#ifdef MSG_NOSIGNAL
  static constexpr int MSG_NOSIGNAL_OR_ZERO = MSG_NOSIGNAL;
#else
  static constexpr int MSG_NOSIGNAL_OR_ZERO = 0;
#endif
  void Answer(int client) {
    timeval timeout{2, 0};
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    // Chromium preconnects sockets and may send its request on one much
    // later. Read until the headers end; answering a socket that sent nothing
    // would hand that answer to whatever request comes on it next.
    std::string head;
    char request[4096];
    while (!stopped_ && head.find("\r\n\r\n") == std::string::npos) {
      const auto n = ::recv(client, request, sizeof request, 0);
      if (n == 0) break;
      if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
        break;
      }
      head.append(request, static_cast<std::size_t>(n));
    }
    if (head.find("\r\n\r\n") == std::string::npos) {
      ::close(client);
      return;
    }
    if (head.starts_with("GET /auth")) {
      const bool agent = head.starts_with("GET /auth-agent"),
                 retry = head.starts_with("GET /auth-retry");
      const std::string login = agent ? kAgentLogin : retry ? kRetryLogin : kLogin;
      const std::string realm = agent ? "Agent" : retry ? "Retry" : "Box";
      if (head.find("Authorization: Basic " + login + "\r\n") == std::string::npos) {
        const std::string body = "<!doctype html><title>Login needed</title>";
        Send(client, "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"" + realm +
                         "\"\r\nContent-Type: text/html\r\n"
                         "Connection: close\r\nContent-Length: " +
                         std::to_string(body.size()) + "\r\n\r\n" + body);
      } else {
        const std::string body = "<!doctype html><title>Authed</title>";
        Send(client,
             "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\nContent-Length: " +
                 std::to_string(body.size()) + "\r\n\r\n" + body);
      }
    } else if (head.starts_with("GET /download")) {
      const std::string body = "downloaded-bytes";
      Send(client,
           "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
           "Content-Disposition: attachment; filename=\"report.txt\"\r\nConnection: close\r\n"
           "Content-Length: " +
               std::to_string(body.size()) + "\r\n\r\n" + body);
    } else if (head.starts_with("GET /slow")) {
      Send(client,
           "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nCache-Control: no-store\r\nConnection: "
           "close\r\n\r\n");
      // Hold the load open, but let the server stop promptly.
      for (int i = 0; i < 300 && !stopped_; ++i) std::this_thread::sleep_for(100ms);
    } else if (head.starts_with("GET /late")) {
      // The document commits a while before the text that matters is there.
      Send(client,
           "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nCache-Control: no-store\r\n"
           "Connection: close\r\n\r\n<!doctype html><title>Late</title><p>first</p>" +
               std::string(2048, ' '));
      for (int i = 0; i < 15 && !stopped_; ++i) std::this_thread::sleep_for(100ms);
      Send(client, "<p id=last>last</p>");
    } else {
      const std::string body =
          head.starts_with("GET /page")    ? kPage
          : head.starts_with("GET /stall") ? "<!doctype html><title>Stalled</title><img src=/slow>"
          : head.starts_with("GET /files") ? kFiles
          : head.starts_with("GET /tall")  ? kTall
                                           : "<!doctype html><title>other</title>";
      Send(
          client,
          "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
          "Connection: close\r\nContent-Length: " +
              std::to_string(body.size()) + "\r\n\r\n" + body);
    }
    ::close(client);
  }
  void Serve() {
    while (!stopped_) {
      const int client = suitecut_test::accept(socket_);
      if (client < 0) continue;
      std::lock_guard lock(mutex_);
      clients_.emplace_back([this, client] { Answer(client); });
    }
  }
  int socket_ = -1;
  unsigned port_ = 0;
  std::atomic_bool stopped_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::vector<std::thread> clients_;
};

// The engine's renderer processes: every descendant with --type=renderer.
std::set<int> renderers_of(int engine) {
  std::map<int, int> parents;
  std::set<int> found;
  FILE* list = ::popen("ps -axww -o pid=,ppid=,command=", "r");
  if (!list) throw std::runtime_error("Cannot list processes");
  std::vector<char> line(1 << 20);
  while (std::fgets(line.data(), static_cast<int>(line.size()), list)) {
    int pid = 0, parent = 0;
    if (std::sscanf(line.data(), "%d %d", &pid, &parent) != 2) continue;
    parents[pid] = parent;
    if (std::strstr(line.data(), "--type=renderer")) found.insert(pid);
  }
  ::pclose(list);
  std::erase_if(found, [&](int pid) {
    for (int depth = 0; depth < 8 && pid > 1; ++depth) {
      if (pid == engine) return false;
      const auto up = parents.find(pid);
      if (up == parents.end()) break;
      pid = up->second;
    }
    return true;
  });
  return found;
}

class Run {
 public:
  explicit Run(fs::path artifacts) : artifacts_(std::move(artifacts)) {}
  Json report{{"ok", false},
              {"stage", "start"},
              {"closed", false},
              {"checks", Json::array{}},
              {"notes", Json::array{}}};

  void check(bool ok, const std::string& name, Json detail = nullptr) {
    Json row{{"name", name}, {"ok", ok}};
    if (!detail.is_null()) row["detail"] = std::move(detail);
    report["checks"].as_array().push_back(std::move(row));
    if (!ok) throw std::runtime_error("Check failed: " + name);
  }
  // Recorded, not required: behaviour that depends on the platform.
  void note(const std::string& name, Json detail) {
    report["notes"].as_array().push_back(Json{{"name", name}, {"detail", std::move(detail)}});
  }
  void stage(const std::string& name) { report["stage"] = name; }
  void write() {
    fs::create_directories(artifacts_);
    std::ofstream(artifacts_ / "results.json") << report.dump() << "\n";
  }

 private:
  fs::path artifacts_;
};

std::string text_of(sc_json* json) {
  std::size_t size = 0;
  const char* data = sc_json_data(json, &size);
  std::string out(data ? data : "", size);
  sc_json_destroy(json);
  return out;
}

// The session's events, kept, so a wait can look back as well as ahead.
class Events {
 public:
  explicit Events(sc_session* session) : session_(session) {}
  // Events from here on are what later waits look at.
  void mark() { from_ = seen_.size(); }
  Json wait(const std::function<bool(sc_event_kind, const Json&)>& match,
            std::chrono::milliseconds limit = 15s) {
    const auto deadline = Clock::now() + limit;
    std::size_t at = from_;
    for (;;) {
      for (; at < seen_.size(); ++at)
        if (match(kinds_[at], seen_[at])) return seen_[at];
      const auto left =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (left <= 0) return Json{};
      sc_event* event = nullptr;
      sc_error error;
      const auto status = sc_session_next_event(
          session_, static_cast<uint32_t>(std::min<long long>(left, 1000)), &event, &error);
      if (status == SC_TIMEOUT) continue;
      if (status != SC_OK) throw std::runtime_error(std::string("next event: ") + error.message);
      std::size_t size = 0;
      const char* data = sc_event_json(event, &size);
      kinds_.push_back(sc_event_kind_of(event));
      seen_.push_back(Json::parse(std::string_view(data, size)));
      sc_event_destroy(event);
    }
  }
  Json all() const {
    Json::array out;
    for (const auto& event : seen_) out.push_back(event);
    return out;
  }

 private:
  sc_session* session_;
  std::vector<Json> seen_;
  std::vector<sc_event_kind> kinds_;
  std::size_t from_ = 0;
};

fs::path runtime_from(const fs::path& given) {
  if (fs::is_regular_file(given)) return given.parent_path();  // the engine inside a runtime
  return given;
}

int host_events_main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: suitecut-native-cef_host_events RUNTIME ARTIFACTS\n";
    return 2;
  }
  Run run(fs::absolute(argv[2]));
  fs::remove(fs::absolute(argv[2]) / "results.json");
  char session_dir[] = "/tmp/sc-he-XXXXXX";  // short: the socket path must fit sun_path
  char profile_dir[] = "/tmp/sc-he-profile-XXXXXX";
  if (!::mkdtemp(session_dir) || !::mkdtemp(profile_dir)) {
    std::perror("mkdtemp");
    return 1;
  }
  sc_session* session = nullptr;
  sc_view* view = nullptr;
  int engine_pid = 0;
  std::unique_ptr<Events> events;
  try {
    const auto runtime_path = fs::absolute(runtime_from(argv[1])).lexically_normal().string();
    run.stage("inspect");
    sc_runtime_options runtime_options;
    sc_runtime_options_init(&runtime_options);
    runtime_options.path = runtime_path.c_str();
    sc_runtime_info runtime;
    sc_runtime_info_init(&runtime);
    sc_error error;
    if (sc_runtime_inspect(&runtime_options, &runtime, &error) != SC_OK)
      throw std::runtime_error(std::string("inspect: ") + error.message);
    run.report["runtime"] = Json{{"path", runtime_path}, {"service", runtime.service_version}};

    run.stage("session");
    PageServer pages;
    sc_session_options options;
    sc_session_options_init(&options);
    options.runtime = &runtime;
    options.name = "host-events";
    options.directory = session_dir;
    options.profile = profile_dir;
    options.owner = "events";
    options.client_name = "cef_host_events";
    options.timeout_ms = 20000;
    // devtools: the crash checks kill a renderer with Page.crash.
    options.flags = SC_SESSION_START | SC_SESSION_PROMPTS | SC_SESSION_DEVTOOLS;
    if (sc_session_open(&options, &session, &error) != SC_OK)
      throw std::runtime_error(std::string("open: ") + error.message);
    sc_json* described = nullptr;
    if (sc_session_describe(session, &described, &error) != SC_OK)
      throw std::runtime_error("describe");
    const auto hello = Json::parse(text_of(described));
    engine_pid = static_cast<int>(hello.at("engine").at("pid").as_int());
    std::vector<std::string> capabilities;
    for (const auto& name : hello.at("capabilities").as_array())
      capabilities.push_back(name.as_string());
    const auto has = [&](const char* name) {
      return std::find(capabilities.begin(), capabilities.end(), name) != capabilities.end();
    };
    run.check(has("tabs.stop") && has("tab.loading") && has("tab.title") && has("view.cursor") &&
                  has("input.ime") && has("input.edit") && has("prompts"),
              "the real engine reports host events", hello.at("capabilities"));
    events = std::make_unique<Events>(session);
    events->wait([](sc_event_kind kind, const Json&) { return kind == SC_EVENT_RESYNC; }, 5s);

    // 1. Loading state and titles.
    run.stage("loading");
    events->mark();
    sc_tab tab;
    sc_tab_init(&tab);
    if (sc_tab_open(session, pages.Url("/page").c_str(), 0, &tab, &error) != SC_OK)
      throw std::runtime_error(std::string("open tab: ") + error.message);
    const int page = tab.page;
    const auto on = [page](sc_event_kind want) {
      return [page, want](sc_event_kind kind, const Json& event) {
        return kind == want && ((event.contains("page") && event.at("page") == Json(page)) ||
                                (event.contains("view") && event.at("view") == Json(page)));
      };
    };
    // The end of this tab's load that started since the last mark. A progress
    // report that comes before the load starts says "not loading" too.
    const auto load_ends = [&] {
      bool loading = false;  // the wait sees each event once, in order
      return events->wait([&](sc_event_kind kind, const Json& event) {
        if (!on(SC_EVENT_TAB_LOADING)(kind, event)) return false;
        if (event.at("loading") == Json(true)) loading = true;
        return loading && event.at("loading") == Json(false);
      });
    };
    const auto started = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_LOADING)(kind, event) && event.at("loading") == Json(true);
    });
    run.check(started.is_object(), "a load start is SC_EVENT_TAB_LOADING", started);
    const auto finished = load_ends();
    // The first navigation replaces the new tab's about:blank, so whether
    // anything is behind it is the engine's; nothing is ahead.
    run.check(finished.is_object() && finished.at("canGoForward") == Json(false),
              "the load finishes", finished);
    const auto titled = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_TITLE)(kind, event) && event.at("title") == Json("Host events");
    });
    run.check(titled.is_object(), "the page's title is SC_EVENT_TAB_TITLE");
    const auto changed = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_TITLE)(kind, event) && event.at("title") == Json("Changed");
    });
    run.check(changed.is_object(), "a script's title change is SC_EVENT_TAB_TITLE");
    double best = 0;
    const auto so_far = events->all();  // named: a temporary would end before the loop
    for (const auto& event : so_far.as_array())
      if (event.at("type") == Json("tab.loading") && event.at("page") == Json(page))
        best = std::max(best, event.at("progress").as_double());
    run.check(best == 1, "progress reaches 1", best);
    sc_json* listed = nullptr;
    if (sc_tab_list(session, &listed, &error) != SC_OK) throw std::runtime_error("list");
    const auto tabs = Json::parse(text_of(listed));
    bool listed_state = false;
    for (const auto& entry : tabs.at("tabs").as_array())
      if (entry.at("page") == Json(page))
        listed_state = entry.at("loading") == Json(false) &&
                       entry.at("canGoBack") == finished.at("canGoBack") &&
                       entry.at("title") == Json("Changed");
    run.check(listed_state, "the tab lists as loaded", tabs);

    // Agent calls claim the tab, so the person lets it go first.
    const auto evaluate = [&](const std::string& expression) {
      sc_tab released;
      sc_tab_init(&released);
      sc_tab_release(session, page, &released, &error);
      const auto arguments = Json{{"expression", expression}}.dump();
      sc_json* reply = nullptr;
      if (sc_agent_call(session, page, "evaluate", arguments.data(), arguments.size(), 0, 0, &reply,
                        &error) != SC_OK)
        throw std::runtime_error("evaluate " + expression + ": " + error.message);
      return text_of(reply);
    };
    const auto value_is = [&](const std::string& expression, const std::string& expected) {
      return evaluate("String(" + expression + ")").find("\"" + expected + "\"") !=
             std::string::npos;
    };
    // 2. Stopping a slow load. tabs.navigate returns at the commit, while
    // the page's image still hangs.
    run.stage("stop");
    events->mark();
    const auto navigate_at = Clock::now();
    const auto committed =
        sc_tab_navigate(session, page, pages.Url("/stall").c_str(), &tab, &error);
    const auto commit_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - navigate_at).count();
    run.check(committed == SC_OK && commit_ms < 10000,
              "sc_tab_navigate returns at the commit of a page still loading",
              Json{{"ms", commit_ms}, {"error", committed == SC_OK ? "" : error.message}});
    const auto slow = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_LOADING)(kind, event) && event.at("loading") == Json(true);
    });
    run.check(slow.is_object(), "the slow page is loading");
    sc_json* still = nullptr;
    sc_tab_list(session, &still, &error);
    const auto still_tabs = Json::parse(text_of(still));
    bool still_loading = false;
    for (const auto& entry : still_tabs.at("tabs").as_array())
      if (entry.at("page") == Json(page)) still_loading = entry.at("loading") == Json(true);
    run.check(still_loading, "and it is still loading after the navigation returned", still_tabs);
    std::this_thread::sleep_for(500ms);
    const auto stop_at = Clock::now();
    events->mark();
    run.check(sc_tab_stop(session, page, &tab, &error) == SC_OK && tab.control == SC_CONTROL_HUMAN,
              std::string("sc_tab_stop answers and takes the tab: ") + error.message);
    const auto stopped = events->wait(
        [&](sc_event_kind kind, const Json& event) {
          return on(SC_EVENT_TAB_LOADING)(kind, event) && event.at("loading") == Json(false);
        },
        10s);
    const auto stop_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - stop_at).count();
    run.check(stopped.is_object() && stopped.at("canGoBack") == Json(true) && stop_ms < 5000,
              "stopping ends the load at once, well before the server would",
              Json{{"ms", stop_ms}, {"event", stopped}});

    // 3. Dialogs as prompts.
    run.stage("dialogs");
    if (sc_tab_navigate(session, page, pages.Url("/page").c_str(), &tab, &error) != SC_OK)
      throw std::runtime_error(std::string("navigate back: ") + error.message);
    const auto prompt_opened = [&](const std::string& dialog, const std::string& message) {
      const auto opened = events->wait([&](sc_event_kind kind, const Json& event) {
        return kind == SC_EVENT_PROMPT_OPENED && event.at("prompt").at("page") == Json(page) &&
               event.at("prompt").at("dialog") == Json(dialog) &&
               event.at("prompt").at("message") == Json(message);
      });
      if (!opened.is_object())
        throw std::runtime_error("no prompt for the " + dialog + " " + message);
      return opened.at("prompt");
    };
    const auto prompt_closed = [&](const std::string& id) {
      return events->wait([&](sc_event_kind kind, const Json& event) {
        return kind == SC_EVENT_PROMPT_CLOSED && event.at("prompt") == Json(id);
      });
    };
    events->mark();
    evaluate("setTimeout(()=>{window.answer=confirm('Proceed?')},0);1");
    const auto confirm = prompt_opened("confirm", "Proceed?");
    run.check(confirm.at("kind") == Json("dialog") &&
                  confirm.at("url").as_string().starts_with(pages.Url("")),
              "a confirm is SC_EVENT_PROMPT_OPENED", confirm);
    run.check(sc_prompt_answer_dialog(session, confirm.at("id").as_string().c_str(), 1, nullptr,
                                      &error) == SC_OK,
              std::string("the host accepts it: ") + error.message);
    const auto accepted = prompt_closed(confirm.at("id").as_string());
    run.check(accepted.is_object() && accepted.at("outcome") == Json("accepted"),
              "it closes, accepted", accepted);
    run.check(value_is("window.answer", "true"), "the page got true");

    events->mark();
    evaluate("setTimeout(()=>{window.answer=prompt('Name?','nobody')},0);1");
    const auto asked = prompt_opened("prompt", "Name?");
    run.check(asked.at("defaultValue") == Json("nobody"), "a prompt carries its default", asked);
    run.check(sc_prompt_answer_dialog(session, asked.at("id").as_string().c_str(), 1, "Ada",
                                      &error) == SC_OK,
              "the host answers it with text");
    run.check(prompt_closed(asked.at("id").as_string()).is_object(), "it closes");
    run.check(value_is("window.answer", "Ada"), "the page got the text");
    run.check(sc_prompt_answer_dialog(session, asked.at("id").as_string().c_str(), 1, nullptr,
                                      &error) == SC_REFUSED,
              "a second answer is refused");

    events->mark();
    evaluate("setTimeout(()=>{window.answer=confirm('Go?')},0);1");
    const auto declined = prompt_opened("confirm", "Go?");
    sc_prompt_answer_dialog(session, declined.at("id").as_string().c_str(), 0, nullptr, &error);
    run.check(prompt_closed(declined.at("id").as_string()).at("outcome") == Json("dismissed"),
              "a dismissed confirm");
    run.check(value_is("window.answer", "false"), "the page got false");

    // A navigation while a dialog is open closes it, unanswered.
    events->mark();
    evaluate("setTimeout(()=>{alert('Interrupted')},0);1");
    const auto interrupted = prompt_opened("alert", "Interrupted");
    // The navigation runs on its own thread, so the dialog's closing is seen
    // whether or not the navigation returns.
    std::atomic<int> navigated{-1};
    std::string navigate_error;
    std::thread navigating([&] {
      sc_tab moved;
      sc_tab_init(&moved);
      sc_error failure;
      const auto status =
          sc_tab_navigate(session, page, pages.Url("/page?again").c_str(), &moved, &failure);
      if (status != SC_OK) navigate_error = failure.message;
      navigated = status;
    });
    const auto reset = prompt_closed(interrupted.at("id").as_string());
    navigating.join();
    run.note("navigating while a dialog is open",
             Json{{"status", navigated.load()}, {"error", navigate_error}});
    run.check(reset.is_object() && reset.at("outcome") == Json("closed"),
              "a navigation closes an open dialog", reset);
    run.check(navigated == SC_OK, "and the navigation completes", navigate_error);
    // The cursor checks next move over this page, so they wait for it.
    load_ends();

    // 4. The cursor over different elements, through an input-only view.
    run.stage("cursor");
    sc_view_options view_options;
    sc_view_options_init(&view_options);
    view_options.page = page;
    view_options.css_width = 800;
    view_options.css_height = 600;
    if (sc_view_attach(session, &view_options, &view, &error) != SC_OK)
      throw std::runtime_error(std::string("attach: ") + error.message);
    const auto cursor_at = [&](double x, double y, const std::string& want) {
      events->mark();
      sc_pointer_event move;
      sc_pointer_event_init(&move);
      move.x = x;
      move.y = y;
      if (sc_view_pointer(view, &move, &error) != SC_OK)
        throw std::runtime_error(std::string("move: ") + error.message);
      const auto got = events->wait(
          [&](sc_event_kind kind, const Json& event) {
            return on(SC_EVENT_VIEW_CURSOR)(kind, event) && event.at("cursor") == Json(want);
          },
          5s);
      return got.is_object();
    };
    run.check(cursor_at(170, 40, "text"), "over the input the cursor is text");
    run.check(cursor_at(120, 120, "pointer"), "over the link it is pointer");
    run.check(cursor_at(120, 200, "wait"), "over cursor:wait it is wait");
    run.check(cursor_at(600, 500, "default"), "over the page it is default");

    // The pointer leaving the view ends hover: the page gets mouseleave.
    run.check(has("input.pointer.leave") && has("input.modifiers"),
              "hello lists input.pointer.leave and input.modifiers");
    sc_pointer_event leave;
    sc_pointer_event_init(&leave);
    leave.action = SC_POINTER_LEAVE;
    run.check(sc_view_pointer(view, &leave, &error) == SC_OK,
              std::string("SC_POINTER_LEAVE: ") + error.message);
    run.check(value_is("window.left", "1"), "the page gets mouseleave");
    // A Shift whose key-up the app never saw: a press that says nothing is
    // held is a plain press, and lets it go for the presses after it.
    sc_key_event shift;
    sc_key_event_init(&shift);
    shift.key = "Shift";
    sc_view_key(view, &shift, &error);
    const auto press_at = [&](uint32_t modifiers) {
      sc_pointer_event at;
      sc_pointer_event_init(&at);
      at.x = 600;
      at.y = 500;
      at.modifiers = modifiers;
      at.action = SC_POINTER_DOWN;
      sc_view_pointer(view, &at, &error);
      at.action = SC_POINTER_UP;
      sc_view_pointer(view, &at, &error);
    };
    press_at(SC_MODIFIERS_FROM_KEYS);
    press_at(0);
    press_at(SC_MODIFIERS_FROM_KEYS);
    press_at(SC_MODIFIER_SHIFT);
    run.check(value_is("downs.join()", "shift,plain,plain,shift"),
              "a press's modifiers win over a held key, and a key said up is let go",
              evaluate("downs.join()"));

    // 5. IME composition and edit commands in the input.
    run.stage("ime");
    sc_pointer_event press;
    sc_pointer_event_init(&press);
    press.x = 170;
    press.y = 40;
    press.action = SC_POINTER_DOWN;
    sc_view_pointer(view, &press, &error);
    press.action = SC_POINTER_UP;
    sc_view_pointer(view, &press, &error);
    run.check(value_is("document.activeElement.id", "box"), "a click focuses the input");
    events->mark();
    sc_ime_composition composition;
    sc_ime_composition_init(&composition);
    composition.text = "\xe3\x81\x8b\xe3\x81\xaa";  // かな
    composition.size = 6;
    run.check(sc_view_ime_set(view, &composition, &error) == SC_OK,
              std::string("sc_view_ime_set: ") + error.message);
    const auto ime = events->wait(on(SC_EVENT_VIEW_IME), 5s);
    run.check(ime.is_object() && ime.at("range") == Json(Json::array{0, 2}) &&
                  !ime.at("bounds").as_array().empty(),
              "the composition's range and bounds are SC_EVENT_VIEW_IME", ime);
    const auto composing = evaluate("document.getElementById('box').value");
    run.note("value while composing", composing);
    composition.text = "\xe4\xbb\xae\xe5\x90\x8d";  // 仮名
    composition.size = 6;
    run.check(sc_view_ime_commit(view, &composition, &error) == SC_OK, "sc_view_ime_commit");
    run.check(value_is("document.getElementById('box').value", "\xe4\xbb\xae\xe5\x90\x8d"),
              "the committed text is in the input");
    composition.text = "x";
    composition.size = 1;
    sc_view_ime_set(view, &composition, &error);
    run.check(sc_view_ime_cancel(view, &error) == SC_OK, "sc_view_ime_cancel");
    run.check(value_is("document.getElementById('box').value", "\xe4\xbb\xae\xe5\x90\x8d"),
              "a cancelled composition leaves nothing");

    // Edits act on the focused input; the agent calls above left focus there.
    const auto edit = [&](sc_edit_command command) {
      if (sc_view_edit(view, command, &error) != SC_OK)
        throw std::runtime_error(std::string("edit: ") + error.message);
    };
    edit(SC_EDIT_SELECT_ALL);
    edit(SC_EDIT_DELETE);
    run.check(value_is("document.getElementById('box').value", ""),
              "select all and delete empty the input");
    edit(SC_EDIT_UNDO);
    run.check(value_is("document.getElementById('box').value", "\xe4\xbb\xae\xe5\x90\x8d"),
              "undo brings the text back");
    edit(SC_EDIT_REDO);
    run.check(value_is("document.getElementById('box').value", ""), "redo removes it again");
    edit(SC_EDIT_UNDO);
    edit(SC_EDIT_SELECT_ALL);
    edit(SC_EDIT_CUT);
    const bool cut = value_is("document.getElementById('box').value", "");
    edit(SC_EDIT_PASTE);
    edit(SC_EDIT_PASTE);
    const auto pasted = evaluate("document.getElementById('box').value");
    run.note("clipboard: cut then paste twice", Json{{"cutEmptied", cut}, {"after", pasted}});

    // 6. A popup from a click on a target=_blank link has its opener.
    run.stage("popup");
    events->mark();
    press.x = 120;
    press.y = 120;
    press.action = SC_POINTER_DOWN;
    sc_view_pointer(view, &press, &error);
    press.action = SC_POINTER_UP;
    sc_view_pointer(view, &press, &error);
    const auto popup = events->wait([&](sc_event_kind kind, const Json& event) {
      return kind == SC_EVENT_TAB_CHANGED && event.at("tab").contains("opener") &&
             event.at("tab").at("opener") == Json(page);
    });
    run.check(popup.is_object(), "the popup is SC_EVENT_TAB_CHANGED with its opener", popup);
    const int popup_page = static_cast<int>(popup.at("tab").at("page").as_int());
    const auto popup_loaded = events->wait([&](sc_event_kind kind, const Json& event) {
      return kind == SC_EVENT_TAB_LOADING && event.at("page") == Json(popup_page) &&
             event.at("loading") == Json(false);
    });
    run.check(popup_loaded.is_object(), "the popup reports its own loading");

    // 7. A person's prompts.
    run.stage("person");
    char scratch[] = "/tmp/sc-he-files-XXXXXX";
    if (!::mkdtemp(scratch)) throw std::runtime_error("scratch directory");
    const fs::path chosen_dir = scratch;
    const auto chosen = (chosen_dir / "chosen.txt").string();
    std::ofstream(chosen) << "chosen";
    const auto person_opened = [&](const char* kind, std::chrono::milliseconds limit = 15s) {
      return events->wait(
          [&](sc_event_kind event_kind, const Json& event) {
            return event_kind == SC_EVENT_PROMPT_OPENED &&
                   event.at("prompt").at("page") == Json(page) &&
                   event.at("prompt").at("kind") == Json(kind);
          },
          limit);
    };
    const auto click = [&](double x, double y) {
      sc_pointer_event at;
      sc_pointer_event_init(&at);
      at.x = x;
      at.y = y;
      at.action = SC_POINTER_DOWN;
      sc_view_pointer(view, &at, &error);
      at.action = SC_POINTER_UP;
      sc_view_pointer(view, &at, &error);
    };
    // A file chooser, from the person's click on a file input. The click waits for the end
    // of this tab's own load: the popup's finished load is still among the events since the
    // last mark, and a click sent at the commit can arrive before the page has a layout.
    events->mark();
    if (sc_tab_navigate(session, page, pages.Url("/files").c_str(), &tab, &error) != SC_OK)
      throw std::runtime_error(std::string("navigate to files: ") + error.message);
    load_ends();
    events->mark();
    click(170, 40);
    auto opened = person_opened("file");
    run.check(opened.is_object() && opened.at("prompt").at("mode") == Json("open"),
              "a click on a file input is a file prompt", opened);
    auto id = opened.at("prompt").at("id").as_string();
    const char* relative[] = {"chosen.txt"};
    run.check(sc_prompt_answer_files(session, id.c_str(), relative, 1, &error) == SC_REFUSED,
              "a relative path is refused", error.message);
    const char* paths[] = {chosen.c_str()};
    run.check(sc_prompt_answer_files(session, id.c_str(), paths, 1, &error) == SC_OK,
              std::string("sc_prompt_answer_files: ") + error.message);
    const auto picked = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_TITLE)(kind, event) && event.at("title") == Json("files:chosen.txt");
    });
    run.check(picked.is_object(), "the page's input has the chosen file");
    events->mark();
    click(170, 40);
    opened = person_opened("file");
    run.check(opened.is_object(), "a second click opens another file prompt");
    id = opened.at("prompt").at("id").as_string();
    run.check(sc_prompt_cancel(session, id.c_str(), &error) == SC_OK,
              "sc_prompt_cancel cancels it");
    run.check(events
                  ->wait([&](sc_event_kind kind, const Json& event) {
                    return kind == SC_EVENT_PROMPT_CLOSED && event.at("prompt") == Json(id) &&
                           event.at("outcome") == Json("dismissed");
                  })
                  .is_object(),
              "a cancelled chooser closes, dismissed");
    events->mark();
    click(170, 40);
    opened = person_opened("file");
    id = opened.is_object() ? opened.at("prompt").at("id").as_string() : "";
    if (sc_tab_navigate(session, page, pages.Url("/page?files-left").c_str(), &tab, &error) !=
        SC_OK)
      throw std::runtime_error(std::string("navigate away: ") + error.message);
    const auto dropped = events->wait([&](sc_event_kind kind, const Json& event) {
      return kind == SC_EVENT_PROMPT_CLOSED && event.at("prompt") == Json(id);
    });
    run.check(!id.empty() && dropped.is_object() && dropped.at("outcome") == Json("closed"),
              "a navigation closes a held file chooser", dropped);
    {
      // An owner with no prompt host: its page's chooser is cancelled, as a
      // person cancelling it, instead of waiting on a dialog nobody sees.
      sc_session_options plain_options;
      sc_session_options_init(&plain_options);
      plain_options.runtime = &runtime;
      plain_options.name = "host-events";
      plain_options.directory = session_dir;
      plain_options.owner = "no-prompts";
      plain_options.client_name = "cef_host_events";
      plain_options.timeout_ms = 20000;
      sc_session* plain = nullptr;
      if (sc_session_open(&plain_options, &plain, &error) != SC_OK)
        throw std::runtime_error(std::string("open without prompts: ") + error.message);
      sc_tab own;
      sc_tab_init(&own);
      bool own_open = false;
      sc_view* own_view = nullptr;
      // Closed on every way out, a failed check included, so a failure here
      // leaves no second session or engine running.
      struct Closer {
        sc_session*& session;
        sc_view*& view;
        sc_tab& tab;
        bool& open;
        ~Closer() {
          sc_error ignored;
          if (view) sc_view_destroy(view);
          if (open) sc_tab_close(session, tab.page, &ignored);
          sc_session_destroy(session);
        }
      } closer{plain, own_view, own, own_open};
      if (sc_tab_open(plain, pages.Url("/files").c_str(), 0, &own, &error) != SC_OK)
        throw std::runtime_error(std::string("open files without prompts: ") + error.message);
      own_open = true;
      sc_view_options own_options;
      sc_view_options_init(&own_options);
      own_options.page = own.page;
      own_options.css_width = 800;
      own_options.css_height = 600;
      if (sc_view_attach(plain, &own_options, &own_view, &error) != SC_OK)
        throw std::runtime_error(std::string("attach without prompts: ") + error.message);
      // The tab as the session lists it, or {"error": ...} when it cannot be
      // listed or is missing, so a failed check says which.
      const auto listed_tab = [&] {
        sc_json* listed = nullptr;
        if (sc_tab_list(plain, &listed, &error) != SC_OK)
          return Json{{"error", std::string("sc_tab_list: ") + error.message}};
        // Kept in a local: in C++20 a range-for extends the life of no
        // temporary in its range expression, so iterating the parsed reply's
        // array directly would read a destroyed reply.
        const auto reply = Json::parse(text_of(listed));
        for (const auto& item : reply.at("tabs").as_array())
          if (item.at("page") == Json(own.page)) return item;
        return Json{{"error", "the tab is not listed"}, {"listed", reply}};
      };
      const auto titled = [](const Json& tab, const char* title) {
        return tab.contains("title") && tab.at("title") == Json(title);
      };
      // The title is parsed before the input: wait for the load to finish, so
      // the click lands on a laid-out input.
      Json loaded;
      for (int i = 0; i < 100; ++i) {
        loaded = listed_tab();
        if (titled(loaded, "Files") && loaded.at("loading") == Json(false)) break;
        std::this_thread::sleep_for(50ms);
      }
      run.check(titled(loaded, "Files") && loaded.at("loading") == Json(false),
                "without a prompt host the files page loads", loaded);
      sc_pointer_event at;
      sc_pointer_event_init(&at);
      at.x = 170;
      at.y = 40;
      at.action = SC_POINTER_DOWN;
      const bool down = sc_view_pointer(own_view, &at, &error) == SC_OK;
      at.action = SC_POINTER_UP;
      const bool up = down && sc_view_pointer(own_view, &at, &error) == SC_OK;
      run.check(up, "without a prompt host the click reaches the page",
                up ? Json() : Json(error.message));
      Json seen;
      for (int i = 0; i < 100 && !titled(seen = listed_tab(), "files:cancel"); ++i)
        std::this_thread::sleep_for(50ms);
      run.check(titled(seen, "files:cancel"), "with no prompt host a file chooser is cancelled",
                seen);
    }

    // Permissions: each request asks; nothing is remembered. Which requests
    // reach CEF's permission prompt is CEF's, so each kind is tried and
    // noted; one that asks must ask again.
    struct Request {
      const char* name;
      const char* start;  // sets window.answer when the page hears back
      bool allow;
    };
    const Request requests[] = {
        {"geolocation",
         "navigator.geolocation.getCurrentPosition(()=>{window.answer='ok'},e=>{window.answer='"
         "error:'+e.code})",
         false},
        {"notifications", "Notification.requestPermission().then(r=>{window.answer=r})", true},
        {"midi-sysex",
         "navigator.requestMIDIAccess({sysex:true}).then(()=>{window.answer='ok'},e=>{window."
         "answer=e.name})",
         false},
        {"clipboard-read",
         "navigator.clipboard.readText().then(()=>{window.answer='ok'},e=>{window.answer=e.name})",
         true},
        {"camera",
         "navigator.mediaDevices.getUserMedia({video:true}).then(()=>{window.answer='ok'},e=>{"
         "window.answer=e.name})",
         false},
    };
    const Request* asking = nullptr;
    Json tried = Json::object{};
    for (const auto& request : requests) {
      events->mark();
      evaluate(std::string("window.answer=undefined;") + request.start + ";1");
      opened = person_opened("permission", 6s);
      Json entry{{"prompt", opened}};
      if (opened.is_object()) {
        id = opened.at("prompt").at("id").as_string();
        entry["answered"] = sc_prompt_answer_permission(session, id.c_str(), request.allow ? 1 : 0,
                                                        &error) == SC_OK;
        entry["closed"] = events->wait(
            [&](sc_event_kind kind, const Json& event) {
              return kind == SC_EVENT_PROMPT_CLOSED && event.at("prompt") == Json(id);
            },
            5s);
        if (!asking && opened.at("prompt").at("origin").as_string().starts_with("http://127.0.0.1"))
          asking = &request;
      }
      std::this_thread::sleep_for(500ms);
      entry["page"] = evaluate("String(window.answer)");
      tried[request.name] = std::move(entry);
    }
    run.note("permission requests", tried);
    // Headless Linux CEF 156 refuses every kind above before it calls
    // OnShowPermissionPrompt, so there may be nothing to answer here.
    if (!asking)
      run.note("no permission request reached CEF's prompt on this engine", "not checked");
    if (asking) {
      events->mark();
      evaluate(std::string(asking->start) + ";1");
      opened = person_opened("permission");
      run.check(opened.is_object(), std::string("a second ") + asking->name +
                                        " request asks again: nothing was remembered");
      if (opened.is_object())
        sc_prompt_cancel(session, opened.at("prompt").at("id").as_string().c_str(), &error);
    }

    // An HTTP login, answered by the person. The page starts the load, so
    // the agent holds the tab, without credentials of its own.
    events->mark();
    evaluate("location.href='/auth';1");
    opened = person_opened("auth");
    run.check(opened.is_object() && opened.at("prompt").at("realm") == Json("Box") &&
                  opened.at("prompt").at("scheme").as_string() == "basic" &&
                  opened.at("prompt").at("proxy") == Json(false),
              "a Basic challenge is an auth prompt", opened);
    id = opened.at("prompt").at("id").as_string();
    run.check(sc_prompt_answer_login(session, id.c_str(), "ann", kPassword, &error) == SC_OK,
              std::string("sc_prompt_answer_login: ") + error.message);
    const auto authed = events->wait([&](sc_event_kind kind, const Json& event) {
      return on(SC_EVENT_TAB_TITLE)(kind, event) && event.at("title") == Json("Authed");
    });
    run.check(authed.is_object(), "the login reaches the server");
    std::string leaked;
    const auto everything = events->all();
    if (everything.dump().find(kPassword) != std::string::npos) leaked = "events";
    sc_json* status_json = nullptr;
    if (sc_session_describe(session, &status_json, &error) == SC_OK &&
        text_of(status_json).find(kPassword) != std::string::npos)
      leaked = "describe";
    for (const auto& entry : fs::recursive_directory_iterator(session_dir)) {
      if (!entry.is_regular_file()) continue;
      std::ifstream in(entry.path(), std::ios::binary);
      const std::string contents((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
      if (contents.find(kPassword) != std::string::npos) leaked = entry.path().string();
    }
    run.check(leaked.empty(), "the password is in no event, description or session file", leaked);

    // The agent's credentials on its own tab: they answer with nobody asked.
    // Setting them takes the network tools, which a session started through
    // embed.h does not give agents (core, debug and media).
    const auto credentials = [&](const Json& value) {
      const auto arguments = Json{{"action", "credentials"}, {"credentials", value}}.dump();
      sc_json* reply = nullptr;
      return sc_agent_call(session, page, "network", arguments.data(), arguments.size(), 0, 0,
                           &reply, &error) == SC_OK;
    };
    const bool agent_credentials =
        credentials(Json{{"username", "bob"}, {"password", "pw-agent-5521"}});
    if (agent_credentials) {
      events->mark();
      evaluate("location.href='/auth-agent';1");
      opened = person_opened("auth", 5s);
      const auto agent_authed = events->wait(
          [&](sc_event_kind kind, const Json& event) {
            return on(SC_EVENT_TAB_TITLE)(kind, event) && event.at("title") == Json("Authed");
          },
          5s);
      run.check(!opened.is_object() && agent_authed.is_object(),
                "on the agent's tab its credentials log in, and nobody is asked", opened);
      credentials(Json{{"username", "carl"}, {"password", "wrong-agent-guess"}});
    } else {
      run.note("agent credentials not exercised", error.message);
    }
    // Wrong agent credentials are tried once, then the person is asked; the
    // person is asked again while their answer is wrong.
    events->mark();
    evaluate("location.href='/auth-retry';1");
    opened = person_opened("auth");
    run.check(opened.is_object() && opened.at("prompt").at("realm") == Json("Retry"),
              agent_credentials ? "rejected agent credentials ask the person"
                                : "a second realm asks the person",
              opened);
    id = opened.is_object() ? opened.at("prompt").at("id").as_string() : "";
    events->mark();
    run.check(
        sc_prompt_answer_login(session, id.c_str(), "carl", "wrong-person-guess", &error) == SC_OK,
        std::string("a wrong login is an answer: ") + error.message);
    opened = person_opened("auth");
    run.check(opened.is_object() && opened.at("prompt").at("id") != Json(id),
              "a rejected answer asks again", opened);
    id = opened.is_object() ? opened.at("prompt").at("id").as_string() : "";
    run.check(sc_prompt_answer_login(session, id.c_str(), "carl", "pw-retry-7730", &error) == SC_OK,
              std::string("the right login: ") + error.message);
    run.check(events
                  ->wait([&](sc_event_kind kind, const Json& event) {
                    return on(SC_EVENT_TAB_TITLE)(kind, event) &&
                           event.at("title") == Json("Authed");
                  })
                  .is_object(),
              "the person's login reaches the server");
    if (agent_credentials) credentials(Json(nullptr));

    // Downloads: on the agent's tab, the agent's policy; on the person's, a prompt.
    events->mark();
    evaluate("location.href='/download';1");
    opened = person_opened("download", 4s);
    run.check(!opened.is_object(), "a download on the agent's tab asks nobody", opened);
    events->mark();
    std::thread downloading([&] {
      sc_tab moved;
      sc_tab_init(&moved);
      sc_error failure;
      sc_tab_navigate(session, page, pages.Url("/download").c_str(), &moved,
                      &failure);  // never commits
    });
    opened = person_opened("download");
    downloading.join();
    run.check(opened.is_object() && opened.at("prompt").at("suggestedName") == Json("report.txt"),
              "a download on the person's tab asks where", opened);
    id = opened.at("prompt").at("id").as_string();
    const auto saved = (chosen_dir / "saved.txt").string();
    run.check(sc_prompt_answer_download(session, id.c_str(), saved.c_str(), &error) == SC_OK,
              std::string("sc_prompt_answer_download: ") + error.message);
    const auto stored = events->wait(
        [&](sc_event_kind kind, const Json& event) {
          return kind == SC_EVENT_PROMPT_CLOSED && event.at("prompt") == Json(id);
        },
        30s);
    std::string contents;
    std::getline(std::ifstream(saved), contents);
    run.check(stored.is_object() && stored.at("outcome") == Json("accepted") &&
                  stored.at("path") == Json(saved) && contents == "downloaded-bytes",
              "the download is saved where the person chose", stored);
    std::error_code removed;
    fs::remove_all(chosen_dir, removed);
    run.note("not exercised here",
             "client certificates (none in the profile), and a host leaving (see the fake engine "
             "tests)");

    // A renderer crash: the tab reports crashed, and navigating recovers it.
    // The view stays attached, as an app's would.
    run.stage("crash");
    const auto listed_tab = [&] {
      sc_json* listing = nullptr;
      if (sc_tab_list(session, &listing, &error) != SC_OK) throw std::runtime_error("list");
      const auto all = Json::parse(text_of(listing));
      for (const auto& entry : all.at("tabs").as_array())
        if (entry.at("page") == Json(page)) return entry;
      return Json{};
    };
    const auto changed_tab = [&](const std::function<bool(const Json&)>& match,
                                 std::chrono::milliseconds limit = 15s) {
      const auto event = events->wait(
          [&](sc_event_kind kind, const Json& event) {
            return kind == SC_EVENT_TAB_CHANGED && event.at("tab").at("page") == Json(page) &&
                   match(event.at("tab"));
          },
          limit);
      return event.is_object() ? event.at("tab") : Json{};
    };
    const auto is_crashed = [](const Json& tab) {
      return tab.is_object() && tab.contains("crashed") && tab.at("crashed") == Json(true);
    };
    const auto crash_page = [&](int which) {
      sc_tab released;
      sc_tab_init(&released);
      sc_tab_release(session, which, &released, &error);
      const auto arguments = Json{{"method", "Page.crash"}}.dump();
      sc_json* reply = nullptr;
      // The renderer dies under the call, so the call may fail. What must hold is that the
      // session let it through, which it does only for a session started with devtools.
      const auto status = sc_agent_call(session, which, "devtools", arguments.data(),
                                        arguments.size(), 0, 0, &reply, &error);
      if (status == SC_OK) sc_json_destroy(reply);
      char code[64] = {};
      if (status == SC_REFUSED) sc_error_refusal(&error, code, sizeof code);
      if (code == std::string("unknown_tool") || code == std::string("forbidden"))
        throw std::runtime_error(std::string("Page.crash did not reach the engine: ") +
                                 error.message);
    };
    const auto crash_renderer = [&] { crash_page(page); };
    // Waits for the listed tab to match.
    const auto listed_until = [&](const std::function<bool(const Json&)>& match) {
      for (int i = 0; i < 100; ++i) {
        if (match(listed_tab())) return true;
        std::this_thread::sleep_for(100ms);
      }
      return false;
    };
    const auto refusal = [&] {
      char code[64] = {};
      sc_error_refusal(&error, code, sizeof code);
      return std::string(code);
    };
    run.check(has("crash") && has("loadError"), "hello lists crash and loadError",
              hello.at("capabilities"));
    events->mark();
    run.check(sc_tab_navigate(session, page, pages.Url("/page").c_str(), &tab, &error) == SC_OK,
              std::string("a live page before the crash: ") + error.message);
    run.check(!listed_tab().contains("crashed") && !listed_tab().contains("loadError"),
              "a live tab lists neither crashed nor loadError", listed_tab());
    events->mark();
    crash_renderer();
    const auto dead = changed_tab(is_crashed);
    run.check(dead.is_object() && dead.at("loading") == Json(false),
              "a renderer crash is SC_EVENT_TAB_CHANGED with crashed:true", dead);
    run.check(is_crashed(listed_tab()), "the crashed tab lists crashed:true", listed_tab());
    events->mark();
    const auto reloaded = sc_tab_history(session, page, SC_HISTORY_RELOAD, &tab, &error);
    run.check(reloaded == SC_OK, std::string("reloading a crashed tab: ") + error.message);
    const auto back = changed_tab([&](const Json& tab) { return !is_crashed(tab); });
    run.check(back.is_object(), "the reload recovers it: SC_EVENT_TAB_CHANGED without crashed",
              back);
    bool titled_again = false;
    for (int i = 0; i < 50 && !titled_again; ++i) {
      const auto now = listed_tab();
      titled_again = !is_crashed(now) && now.at("title") == Json("Host events");
      if (!titled_again) std::this_thread::sleep_for(100ms);
    }
    run.check(titled_again, "the recovered page runs script again", listed_tab());
    try {
      run.note("an agent call after the recovery", Json(evaluate("String(1+1)")));
    } catch (const std::exception& failure) {
      run.note("an agent call after the recovery", Json(std::string("failed: ") + failure.what()));
    }
    events->mark();
    crash_renderer();
    run.check(changed_tab(is_crashed).is_object(), "a second crash is reported");
    run.check(sc_tab_navigate(session, page, pages.Url("/files").c_str(), &tab, &error) == SC_OK,
              std::string("navigating a crashed tab to a URL: ") + error.message);
    bool moved = false;
    for (int i = 0; i < 50 && !moved; ++i) {
      const auto now = listed_tab();
      moved = !is_crashed(now) && now.at("url") == Json(pages.Url("/files")) &&
              now.at("title") == Json("Files");
      if (!moved) std::this_thread::sleep_for(100ms);
    }
    run.check(moved, "the crashed tab recovers and loads the URL", listed_tab());

    // While one tab is crashed, the engine, the session and other tabs carry
    // on, and the crashed tab refuses what it can't do plainly.
    sc_tab second;
    sc_tab_init(&second);
    run.check(sc_tab_open(session, pages.Url("/page").c_str(), 0, &second, &error) == SC_OK,
              std::string("opening a second tab: ") + error.message);
    const int other = second.page;
    events->mark();
    crash_renderer();
    run.check(changed_tab(is_crashed).is_object(), "a third crash is reported");
    run.check(sc_tab_navigate(session, other, pages.Url("/files").c_str(), &second, &error) ==
                  SC_OK,
              std::string("another tab navigates while one is crashed: ") + error.message);
    {
      sc_json* again = nullptr;
      const bool described = sc_session_describe(session, &again, &error) == SC_OK;
      const auto now = described ? Json::parse(text_of(again)) : Json{};
      run.check(described && now.at("engine").at("pid") == Json(engine_pid),
                "the session answers with the same engine while a tab is crashed", now);
    }
    const auto shot_path = (fs::absolute(argv[2]) / "crashed.png").string();
    const auto shot = sc_tab_screenshot(session, page, shot_path.c_str(), &error);
    run.check(shot == SC_REFUSED && refusal() == "page_crashed",
              std::string("a screenshot of a crashed tab is refused as page_crashed: ") +
                  error.message);
    run.check(sc_tab_stop(session, page, &tab, &error) == SC_OK && is_crashed(listed_tab()),
              std::string("stopping a crashed tab answers and leaves it crashed: ") +
                  error.message);
    // Back: the recovery goes back, from /files to the page before it.
    events->mark();
    run.check(sc_tab_history(session, page, SC_HISTORY_BACK, &tab, &error) == SC_OK,
              std::string("going back on a crashed tab: ") + error.message);
    run.check(listed_until([&](const Json& now) {
                return !is_crashed(now) && now.at("url") == Json(pages.Url("/page")) &&
                       now.at("title") == Json("Host events");
              }),
              "going back recovers the crashed tab to the page before", listed_tab());
    // An agent's navigation recovers it too.
    events->mark();
    crash_renderer();
    run.check(changed_tab(is_crashed).is_object(), "a crash before the agent's navigation");
    {
      const auto arguments = Json{{"url", pages.Url("/files")}}.dump();
      sc_json* reply = nullptr;
      const auto status = sc_agent_call(session, page, "navigate", arguments.data(),
                                        arguments.size(), 0, 0, &reply, &error);
      const auto answer = status == SC_OK ? Json::parse(text_of(reply)) : Json(error.message);
      run.check(status == SC_OK, "an agent's navigate on a crashed tab answers", answer);
      run.check(listed_until([&](const Json& now) {
                  return !is_crashed(now) && now.at("url") == Json(pages.Url("/files")) &&
                         now.at("title") == Json("Files");
                }),
                "an agent's navigate recovers the crashed tab to its URL", listed_tab());
    }
    // A crashed tab closes, and the others stay.
    events->mark();
    crash_page(other);
    run.check(events
                  ->wait(
                      [&](sc_event_kind kind, const Json& event) {
                        return kind == SC_EVENT_TAB_CHANGED &&
                               event.at("tab").at("page") == Json(other) &&
                               is_crashed(event.at("tab"));
                      },
                      15s)
                  .is_object(),
              "the second tab's crash is reported for it alone");
    run.check(!is_crashed(listed_tab()), "the first tab stays live when the second crashes",
              listed_tab());
    run.check(sc_tab_close(session, other, &error) == SC_OK,
              std::string("a crashed tab closes: ") + error.message);
    run.check(::kill(engine_pid, 0) == 0, "the engine is still running");

    // A failed main-frame load: a port nothing listens on refuses the
    // connection.
    run.stage("loaderror");
    int closed_port = 0;
    {
      const int probe = suitecut_test::socket();
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      socklen_t size = sizeof address;
      if (probe < 0 || ::bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof address) ||
          ::getsockname(probe, reinterpret_cast<sockaddr*>(&address), &size))
        throw std::runtime_error("Cannot find a free port");
      closed_port = ntohs(address.sin_port);
      ::close(probe);
    }
    const auto refused_url = "http://127.0.0.1:" + std::to_string(closed_port) + "/nothing";
    events->mark();
    const auto failed_status = sc_tab_navigate(session, page, refused_url.c_str(), &tab, &error);
    run.note("tabs.navigate to a refused port",
             failed_status == SC_OK ? Json("ok") : Json(std::string(error.message)));
    const auto erred = changed_tab([](const Json& tab) { return tab.contains("loadError"); });
    run.check(erred.is_object() && erred.at("loadError").at("code") == Json(-102) &&
                  erred.at("loadError").at("name") == Json("ERR_CONNECTION_REFUSED") &&
                  erred.at("loadError").at("url") == Json(refused_url),
              "a failed main-frame load is SC_EVENT_TAB_CHANGED with loadError {code, name, url}",
              erred);
    run.check(erred.is_object() && erred.at("url") == Json(refused_url),
              "the tab's url is the URL that failed", erred);
    std::this_thread::sleep_for(1500ms);
    const auto settled = listed_tab();
    run.check(settled.contains("loadError") && settled.at("loadError").at("code") == Json(-102),
              "the load error stays after the error page settles", settled);
    events->mark();
    run.check(sc_tab_navigate(session, page, pages.Url("/page").c_str(), &tab, &error) == SC_OK,
              std::string("navigating away from the error: ") + error.message);
    const auto cleared = changed_tab([](const Json& tab) { return !tab.contains("loadError"); });
    run.check(cleared.is_object() && !listed_tab().contains("loadError"),
              "the next commit clears loadError", listed_tab());

    // A recovery whose own load fails: the tab says so, and the next
    // navigation still recovers it.
    events->mark();
    crash_renderer();
    run.check(changed_tab(is_crashed).is_object(), "a crash before a failing recovery");
    const auto failed_recovery = sc_tab_navigate(session, page, refused_url.c_str(), &tab, &error);
    run.note("recovering a crashed tab to a refused port",
             failed_recovery == SC_OK ? Json("ok") : Json(std::string(error.message)));
    run.check(listed_until([&](const Json& now) {
                return now.contains("loadError") &&
                       now.at("loadError").at("url") == Json(refused_url);
              }),
              "a recovery whose load fails reports its loadError", listed_tab());
    run.note("the tab after a failed recovery", listed_tab());
    events->mark();
    run.check(sc_tab_navigate(session, page, pages.Url("/page").c_str(), &tab, &error) == SC_OK,
              std::string("navigating after a failed recovery: ") + error.message);
    run.check(listed_until([&](const Json& now) {
                return !is_crashed(now) && !now.contains("loadError") &&
                       now.at("title") == Json("Host events");
              }),
              "the next navigation recovers the tab after a failed recovery", listed_tab());

    // Certificates. Both servers show the one certificate, on two ports.
    run.stage("certificates");
    const suitecut_test::TestCertificate own_certificate;
    suitecut_test::TlsServer secure(own_certificate), beside(own_certificate);
    const auto certificate_of = [&] {
      sc_json* out = nullptr;
      if (sc_tab_certificate(session, page, &out, &error) != SC_OK)
        throw std::runtime_error(std::string("certificate: ") + error.message);
      return Json::parse(text_of(out));
    };
    const auto accept = [&](const std::string& origin, const std::string& sha256) {
      return sc_tab_accept_certificate(session, page, origin.c_str(), sha256.c_str(), &error);
    };
    // Loads |url| and gives the loadError it ends in.
    const auto refused_at = [&](const std::string& url) {
      sc_tab_navigate(session, page, url.c_str(), &tab, &error);
      listed_until([&](const Json& now) {
        return now.contains("loadError") && now.at("loadError").at("url") == Json(url);
      });
      const auto now = listed_tab();
      return now.contains("loadError") ? now.at("loadError") : Json::object{};
    };
    run.check(
        certificate_of().at("certificate").is_null() && certificate_of().at("connection").is_null(),
        "an http page has no certificate", certificate_of());
    const auto sha256 = own_certificate.Sha256();
    const auto secure_url = secure.Origin("localhost") + "/";
    const auto untrusted = refused_at(secure_url);
    run.check(
        untrusted.contains("certificate") &&
            untrusted.at("name") == Json("ERR_CERT_AUTHORITY_INVALID") &&
            untrusted.at("origin") == Json(secure.Origin("localhost")) &&
            untrusted.at("acceptable") == Json(true) &&
            untrusted.at("certificate").at("sha256") == Json(sha256) &&
            untrusted.at("certificate").at("trusted") == Json(false) &&
            untrusted.at("certificate").at("subject").at("commonName") == Json("local.test") &&
            untrusted.at("certificate").at("issuer").at("organization") == Json("Suitecut Tests") &&
            untrusted.at("certificate").at("expires").as_double() >
                untrusted.at("certificate").at("validFrom").as_double(),
        "a loopback server's untrusted certificate is refused, with its details", untrusted);
    run.check(refused_at(secure_url).contains("certificate") && secure.served() == 0,
              "asking again does not accept it, and the server was sent nothing");
    run.check(certificate_of().at("certificate").is_null(),
              "a refused page shows no certificate of its own", certificate_of());
    {
      auto stopping = std::make_unique<suitecut_test::TlsServer>(own_certificate);
      const auto url = stopping->Origin("localhost") + "/";
      run.check(refused_at(url).contains("certificate"), "a server that will stop is refused too");
      stopping.reset();
      sc_tab_navigate(session, page, url.c_str(), &tab, &error);
      run.check(listed_until([&](const Json& now) {
                  return now.contains("loadError") &&
                         now.at("loadError").at("name") == Json("ERR_CONNECTION_REFUSED") &&
                         !now.at("loadError").contains("certificate") &&
                         !now.at("loadError").contains("acceptable");
                }),
                "once it has stopped, its failure names no certificate", listed_tab());
      refused_at(secure_url);
    }
    run.check(accept(beside.Origin("localhost"), sha256) == SC_REFUSED &&
                  accept(secure.Origin("localhost"), std::string(64, '0')) == SC_REFUSED,
              "another origin or certificate than the refused one is not accepted");
    run.check(accept(secure.Origin("localhost"), sha256) == SC_OK,
              std::string("the host accepts it: ") + error.message);
    events->mark();
    run.check(sc_tab_navigate(session, page, secure_url.c_str(), &tab, &error) == SC_OK &&
                  listed_until([&](const Json& now) {
                    return !now.contains("loadError") && now.at("title") == Json("Secure local");
                  }),
              std::string("the page then loads: ") + error.message, listed_tab());
    const auto certified = events->wait([&](sc_event_kind kind, const Json& event) {
      return kind == SC_EVENT_TAB_CERTIFICATE && event.at("page") == Json(page) &&
             event.at("certificate").is_object();
    });
    run.check(certified.is_object() && certified.at("origin") == Json(secure.Origin("localhost")) &&
                  certified.at("certificate").at("sha256") == Json(sha256) &&
                  certified.at("certificate").at("trusted") == Json(false) &&
                  certified.at("connection").at("protocol") == Json("TLS 1.3"),
              "the page's certificate is SC_EVENT_TAB_CERTIFICATE", certified);
    run.check(certificate_of().at("certificate") == certified.at("certificate"),
              "and what sc_tab_certificate answers", certificate_of());
    run.check(refused_at(beside.Origin("localhost") + "/").contains("certificate") &&
                  beside.served() == 0,
              "the same certificate on another port is refused", listed_tab());
    run.check(refused_at(secure.Origin("127.0.0.1") + "/").contains("certificate"),
              "and on another loopback name of the same server", listed_tab());
    run.check(sc_tab_navigate(session, page, secure_url.c_str(), &tab, &error) == SC_OK &&
                  listed_until([&](const Json& now) {
                    return !now.contains("loadError") && now.at("title") == Json("Secure local");
                  }),
              "the accepted origin still loads after those", listed_tab());
    events->mark();
    run.check(sc_tab_navigate(session, page, pages.Url("/page").c_str(), &tab, &error) == SC_OK,
              std::string("leaving for http: ") + error.message);
    run.check(events
                  ->wait([&](sc_event_kind kind, const Json& event) {
                    return kind == SC_EVENT_TAB_CERTIFICATE && event.at("page") == Json(page) &&
                           event.at("certificate").is_null();
                  })
                  .is_object(),
              "leaving for an http page reports none");

    // A sleep ends a hidden tab's renderer, and first of all loses nothing.
    run.stage("sleep");
    run.check(has("tabs.sleep"), "hello lists tabs.sleep", hello.at("capabilities"));
    // Not to be told apart from a page that still loads, so a check that means
    // another reason waits for the load to end.
    const auto at_rest = [&](int id) {
      for (int i = 0; i < 100; ++i) {
        sc_json* listing = nullptr;
        if (sc_tab_list(session, &listing, &error) != SC_OK) throw std::runtime_error("list");
        const auto all = Json::parse(text_of(listing));
        for (const auto& entry : all.at("tabs").as_array())
          if (entry.at("page") == Json(id) && entry.at("loading") == Json(false)) return entry;
        std::this_thread::sleep_for(100ms);
      }
      throw std::runtime_error("the tab does not finish loading");
    };
    std::string said;
    const auto stays_awake = [&](int id, const std::string& why) {
      at_rest(id);
      const auto status = sc_tab_sleep(session, id, nullptr, &error);
      // Listing the tabs clears the error.
      const auto refused = refusal();
      said = error.message;
      const auto after = at_rest(id);
      run.check(status == SC_REFUSED && refused == "busy" && after.at("sleeping") == Json(false),
                why + " stays awake", Json{{"error", said}, {"tab", after}});
      return after;
    };
    // What a person types, through the view.
    at_rest(page);
    sc_pointer_event into;
    sc_pointer_event_init(&into);
    into.x = 170;
    into.y = 40;
    for (const auto action : {SC_POINTER_DOWN, SC_POINTER_UP}) {
      into.action = action;
      if (sc_view_pointer(view, &into, &error) != SC_OK)
        throw std::runtime_error(std::string("click the input: ") + error.message);
    }
    run.check(listed_tab().at("edited") == Json(false), "a click alone edits nothing",
              listed_tab());
    events->mark();
    sc_key_event letter;
    sc_key_event_init(&letter);
    letter.key = "h";
    for (const int down : {1, 0}) {
      letter.down = down;
      if (sc_view_key(view, &letter, &error) != SC_OK)
        throw std::runtime_error(std::string("type: ") + error.message);
    }
    run.check(
        changed_tab([](const Json& now) { return now.at("edited") == Json(true); }).is_object(),
        "typing is SC_EVENT_TAB_CHANGED with edited:true");
    stays_awake(page, "a tab with typed text");
    run.check(value_is("box.value", "h"), "and keeps the text");

    // The rest in a tab of its own, which no view shows.
    sc_tab quiet;
    sc_tab_init(&quiet);
    if (sc_tab_open(session, pages.Url("/page").c_str(), 0, &quiet, &error) != SC_OK)
      throw std::runtime_error(std::string("open a tab to sleep: ") + error.message);
    const int sleeper = quiet.page;
    const auto evaluate_quiet = [&](const std::string& expression) {
      const auto arguments = Json{{"expression", expression}}.dump();
      sc_json* reply = nullptr;
      const auto status = sc_agent_call(session, sleeper, "evaluate", arguments.data(),
                                        arguments.size(), 0, 0, &reply, &error);
      if (status != SC_OK)
        throw std::runtime_error("evaluate " + expression + ": " + error.message);
      sc_tab released;
      sc_tab_init(&released);
      sc_error ignored;
      sc_tab_release(session, sleeper, &released, &ignored);
      return text_of(reply);
    };
    const auto quiet_is = [&](const std::string& expression, const std::string& expected) {
      return evaluate_quiet("String(" + expression + ")").find("\"" + expected + "\"") !=
             std::string::npos;
    };
    const auto quiet_until = [&](const std::string& expression, const std::string& expected) {
      for (int i = 0; i < 50; ++i) {
        try {
          if (quiet_is(expression, expected)) return true;
        } catch (const std::exception&) {
          // The page is between two documents.
        }
        std::this_thread::sleep_for(100ms);
      }
      return false;
    };
    const auto fresh = [&](const char* path) {
      sc_tab_release(session, sleeper, &quiet, &error);
      if (sc_tab_navigate(session, sleeper, pages.Url(path).c_str(), &quiet, &error) != SC_OK)
        throw std::runtime_error(std::string("navigate the tab to sleep: ") + error.message);
      sc_tab_release(session, sleeper, &quiet, &error);
      return at_rest(sleeper);
    };
    at_rest(sleeper);
    evaluate_quiet("box.value='draft';1");
    run.check(stays_awake(sleeper, "a tab with a changed form").at("edited") == Json(true),
              "a changed form lists edited:true");
    evaluate_quiet("box.value='';1");
    run.check(at_rest(sleeper).at("edited") == Json(false), "and it is over once it is undone");
    evaluate_quiet("window.guard=e=>e.preventDefault();addEventListener('beforeunload',guard);1");
    stays_awake(sleeper, "a tab that asks before it is left");
    evaluate_quiet("removeEventListener('beforeunload',guard);1");
    evaluate_quiet(
        "window.sound=new AudioContext();window.tone=sound.createOscillator();"
        "tone.connect(sound.destination);tone.start();1");
    if (quiet_until("sound.state", "running")) {
      stays_awake(sleeper, "a tab whose script plays a sound");
      run.check(said.find("playing sound") != std::string::npos, "and says it plays: " + said);
      evaluate_quiet("sound.close();1");
    } else {
      run.note("no sound plays here", Json(evaluate_quiet("sound.state")));
    }
    // Two seconds of silence, paused after one, in no document.
    fresh("/page");
    evaluate_quiet(
        "(()=>{const n=16000,b=new DataView(new ArrayBuffer(44+n));"
        "const t=(o,s)=>[...s].forEach((c,i)=>b.setUint8(o+i,c.charCodeAt(0)));"
        "t(0,'RIFF');b.setUint32(4,36+n,true);t(8,'WAVEfmt ');b.setUint32(16,16,true);"
        "b.setUint16(20,1,true);b.setUint16(22,1,true);b.setUint32(24,8000,true);"
        "b.setUint32(28,8000,true);b.setUint16(32,1,true);b.setUint16(34,8,true);"
        "t(36,'data');b.setUint32(40,n,true);for(let i=0;i<n;i++)b.setUint8(44+i,128);"
        "window.player=new Audio(URL.createObjectURL(new Blob([b],{type:'audio/wav'})));"
        "player.loop=true;document.body.append(player);player.play().catch(()=>{})})();1");
    if (quiet_until("player.paused", "false")) {
      run.check(stays_awake(sleeper, "a tab that plays a sound").at("audible") == Json(true),
                "a playing sound lists audible:true");
    } else {
      run.note("no sound plays here", Json(evaluate_quiet("String(player.error)")));
    }
    evaluate_quiet("player.pause();player.remove();player.currentTime=1;1");
    run.check(quiet_until("player.paused&&player.currentTime", "1"), "a sound stands part way");
    stays_awake(sleeper, "a tab with a sound paused part way");
    // A form's answer: loading it again would send the form again.
    evaluate_quiet(
        "(()=>{const f=document.createElement('form');f.method='post';f.action='/page?sent';"
        "document.body.append(f);f.submit()})();1");
    run.check(quiet_until("location.search", "?sent"), "a form is sent");
    stays_awake(sleeper, "a form's answer");

    // A page with nothing to lose sleeps.
    fresh("/files");
    fresh("/tall");
    evaluate_quiet("scrollTo(0,1200);window.marker='awake';1");
    run.check(quiet_is("scrollY", "1200"), "the page is scrolled");
    const auto awake = at_rest(sleeper);
    const auto running = renderers_of(engine_pid);
    events->mark();
    const auto slept = sc_tab_sleep(session, sleeper, &quiet, &error);
    run.check(slept == SC_OK, std::string("a hidden tab with nothing to lose sleeps: ") +
                                  (slept == SC_OK ? "" : error.message));
    run.check(events
                  ->wait([&](sc_event_kind kind, const Json& event) {
                    return kind == SC_EVENT_TAB_CHANGED &&
                           event.at("tab").at("page") == Json(sleeper) &&
                           event.at("tab").at("sleeping") == Json(true);
                  })
                  .is_object(),
              "it is SC_EVENT_TAB_CHANGED with sleeping:true");
    bool ended = false;
    for (int i = 0; i < 50 && !ended; ++i) {
      const auto left = renderers_of(engine_pid);
      for (const int pid : running) ended = ended || !left.contains(pid);
      if (!ended) std::this_thread::sleep_for(100ms);
    }
    run.check(ended, "its renderer process ends",
              Json{{"before", static_cast<std::int64_t>(running.size())}});
    const auto asleep = at_rest(sleeper);
    run.check(asleep.at("sleeping") == Json(true) && !asleep.contains("crashed") &&
                  asleep.at("url") == awake.at("url") && asleep.at("title") == awake.at("title") &&
                  asleep.at("canGoBack") == Json(true),
              "the tab keeps its URL, title and history, and did not crash", asleep);
    events->mark();
    run.check(!events
                   ->wait(
                       [&](sc_event_kind kind, const Json& event) {
                         return kind == SC_EVENT_TAB_CHANGED &&
                                event.at("tab").at("page") == Json(sleeper);
                       },
                       1s)
                   .is_object(),
              "listing it does not wake it, and no crash is reported late");
    run.check(sc_tab_sleep(session, sleeper, &quiet, &error) == SC_OK,
              "putting it to sleep again just answers");
    run.check(value_is("1+1", "2"), "another tab carries on");

    // An agent's call wakes it: a new document, where the old one was scrolled.
    run.check(quiet_is("typeof window.marker", "undefined"), "an agent's call wakes it, reloaded");
    const auto woken = at_rest(sleeper);
    run.check(woken.at("sleeping") == Json(false) && woken.at("url") == awake.at("url"),
              "it is awake at the same URL", woken);
    run.check(quiet_until("Math.round(scrollY)", "1200"), "and scrolled as it was");
    // Straight back from sleep, over the browser's own history.
    at_rest(sleeper);
    auto again = sc_tab_sleep(session, sleeper, &quiet, &error);
    run.check(again == SC_OK,
              std::string("it sleeps again: ") + (again == SC_OK ? "" : error.message));
    run.check(sc_tab_history(session, sleeper, SC_HISTORY_BACK, &quiet, &error) == SC_OK,
              std::string("going back wakes it: ") + error.message);
    const auto went = at_rest(sleeper);
    run.check(went.at("sleeping") == Json(false) && went.at("url") == Json(pages.Url("/files")) &&
                  went.at("canGoForward") == Json(true),
              "at the page before, with the way forward kept", went);
    // What wakes a tab to read it reads the whole page, not its first bytes.
    fresh("/late");
    again = sc_tab_sleep(session, sleeper, &quiet, &error);
    run.check(again == SC_OK, std::string("a page that loads slowly sleeps: ") +
                                  (again == SC_OK ? "" : error.message));
    run.check(quiet_is("!!document.getElementById('last')+document.readyState", "truecomplete"),
              "an agent's call that wakes it waits for it to load");
    sc_tab_close(session, sleeper, &error);

    sc_view_destroy(view);
    view = nullptr;
    run.stage("close");
    if (sc_session_close(session, 1, &error) != SC_OK)
      throw std::runtime_error(std::string("close: ") + error.message);
    sc_session_destroy(session);
    session = nullptr;
    const auto gone_by = Clock::now() + 15s;
    while (::kill(engine_pid, 0) == 0 && Clock::now() < gone_by) std::this_thread::sleep_for(100ms);
    run.check(::kill(engine_pid, 0) != 0, "the engine exits when the session closes");
    run.report["closed"] = true;
    run.stage("complete");
    run.report["ok"] = true;
  } catch (const std::exception& e) {
    run.report["error"] = e.what();
    std::cerr << "cef_host_events: " << e.what() << " (stage " << run.report["stage"].as_string()
              << ")\n";
  }
  if (events) run.report["events"] = events->all();
  if (view) sc_view_destroy(view);
  if (session) {
    sc_error ignored;
    sc_session_close(session, 1, &ignored);
    sc_session_destroy(session);
    const auto gone_by = Clock::now() + 15s;
    while (engine_pid > 0 && ::kill(engine_pid, 0) == 0 && Clock::now() < gone_by)
      std::this_thread::sleep_for(100ms);
  }
  std::error_code ignored;
  fs::remove_all(session_dir, ignored);
  fs::remove_all(profile_dir, ignored);
  run.write();
  Json summary = run.report;
  summary.as_object().erase("events");
  std::cout << summary.dump() << "\n";
  return run.report["ok"].as_bool() ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) { return host_events_main(argc, argv); }
