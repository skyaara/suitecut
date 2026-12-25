// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "include/cef_api_hash.h"
#include "network/network_controls.h"

// Tries every order in which Chromium can report requests, against the class the engine tracks,
// routes and reports them with (network/network_controls.h).
//
// Chromium reports one request from several places: the renderer (requestWillBeSent,
// responseReceived, loadingFinished), the network service (the real headers, preflights), the
// interceptor (Fetch.requestPaused) and the browser (sessions that open and close). Each place
// keeps its own order; between them there is none. World is a small Chromium that makes requests
// and queues those reports. Explore delivers them in every order, with the host's answers and
// the page's own moves (a frame that leaves, a worker that ends, a process that dies) at every
// point in between, and checks what the host is told after every step.
namespace suitecut {
// The class's own state, as text. Two paths that lead to the same text have the same future.
struct NetworkControlsView {
  static std::string Text(const NetworkControls& c) {
    std::ostringstream out;
    for (const auto& [key, r] : c.requests_)
      out << Flat(key) << '=' << r.logical_id << r.session << r.given_up << r.shown << r.finished
          << r.held << r.intercepted_policy << r.route_selection_complete
          << r.route_selection_failed << r.request_headers_ready << r.request_headers_expected
          << r.response_headers_ready << r.response_headers_expected << (r.response ? 'r' : '-')
          << r.error << r.request_header_error << r.response_header_error << r.redirected_from
          << Header(r.info) << Header(r.response) << ';';
    for (const auto& [id, key] : c.logical_) out << 'l' << id << Flat(key);
    for (const auto& id : c.deferred_) out << 'd' << id;
    for (const auto& [id, r] : c.released_) out << 'R' << id << r.error << Header(r.info);
    for (const auto& [id, pause] : c.paused_)
      out << 'p' << id << pause.fetch_id << pause.request.logical_id
          << pause.request.intercepted_policy;
    for (const auto& [key, r] : c.rejected_) out << 'j' << Flat(key) << r.failure_reported;
    for (const auto& [id, w] : c.waiters_) out << 'w' << id << w.action << w.request_id;
    for (const auto& s : c.sessions_) out << 's' << s << ',';
    for (const auto& s : c.network_only_sessions_) out << 'n' << s << ',';
    for (const auto& [s, parent] : c.worker_parents_) out << 'W' << s << '<' << parent << ',';
    for (const auto& s : c.frame_sessions_) out << 'f' << s << ',';
    for (const auto& [frame, loader] : c.documents_) out << 'D' << frame << loader << ',';
    for (const auto& [native, early] : c.early_) {
      out << 'E' << native;
      for (const auto& url : early.urls) out << url << ',';
    }
    for (const auto& [frame, until] : c.removed_) out << 'x' << frame << ',';
    for (const auto& [native, until] : c.unclaimed_) out << 'u' << native << ',';
    out << "|q" << c.request_extras_->Text() << "|a" << c.response_extras_->Text() << '|'
        << c.preflights_->pending() << c.retained_admission_ << c.routes_.size()
        << c.registration_pending_.size() << c.disposed_ << '|' << c.authentication_->pending()
        << c.authentication_->attempts() << c.authentication_->correlations() << '|'
        << c.bodies_->publication().Text() << '|' << c.post_reads_->pending();
    return out.str();
  }
  // What is left when every request is over and nothing more will come.
  static std::string Leftovers(const NetworkControls& c) {
    std::ostringstream out;
    if (!c.requests_.empty()) out << " requests=" << c.requests_.size();
    if (!c.logical_.empty()) out << " ids=" << c.logical_.size();
    if (!c.deferred_.empty()) out << " deferred=" << c.deferred_.size();
    if (!c.paused_.empty()) out << " paused=" << c.paused_.size();
    if (!c.rejected_.empty()) out << " rejected=" << c.rejected_.size();
    if (!c.waiters_.empty()) out << " waiters=" << c.waiters_.size();
    if (c.authentication_->NeedsTick()) out << " logins";
    if (c.preflights_->pending()) out << " preflights=" << c.preflights_->pending();
    if (c.request_extras_->NeedsTick()) out << " request receipts";
    if (c.response_extras_->NeedsTick()) out << " response receipts";
    if (c.post_reads_->pending()) out << " body reads";
    const auto& bodies = c.bodies_->publication();
    if (bodies.NeedsTick() || bodies.QueuedCursor() != bodies.PublishedCursor())
      out << " reports or bodies: " << bodies.Text();
    return out.str();
  }
  static size_t Logins(const NetworkControls& c) {
    return c.authentication_->attempts() + c.authentication_->pending();
  }
  static uint64_t Waiting(const NetworkControls& c) {
    const auto& bodies = c.bodies_->publication();
    return bodies.QueuedCursor() - bodies.PublishedCursor();
  }
  // Requests that are over and that the engine's timer lets go.
  static bool LetsGo(const NetworkControls& c) {
    return !c.preflights_->pending() &&
           std::any_of(c.deferred_.begin(), c.deferred_.end(), [&](const auto& id) {
             return std::none_of(c.paused_.begin(), c.paused_.end(), [&](const auto& pause) {
               return pause.second.request.logical_id == id;
             });
           });
  }
  static bool Holds(const NetworkControls& c) { return c.preflights_->pending(); }
  static std::set<std::string> Sessions(const NetworkControls& c) { return c.sessions_; }
  static std::set<std::string> FrameSessions(const NetworkControls& c) { return c.frame_sessions_; }

 private:
  static std::string Flat(std::string key) {
    std::replace(key.begin(), key.end(), '\n', '/');
    return key;
  }
  static std::string Header(CefRefPtr<CefDictionaryValue> of) {
    auto headers = of ? of->GetDictionary("headers") : nullptr;
    return headers ? headers->GetString("of").ToString() : "";
  }
};
}  // namespace suitecut

namespace {
using Controls = suitecut::NetworkControls;
using View = suitecut::NetworkControlsView;
using Dict = Controls::Dict;

// Who reports: a renderer (one for each session), the network service, the interceptor, the
// browser. Replies to our commands are a line of their own.
enum class Kind {
  Request,
  Redirect,
  Response,
  Data,
  Finished,
  Failed,
  SentHeaders,
  GotHeaders,
  Paused,
  Check,
  CheckAnswered,
  CheckDone,
  Document,
  Removed,
  Left,
  FrameOpens,
  WorkerOpens,
  Closes,
  Crashes,
  WorkerGone,
  Login
};
struct Event {
  Kind kind;
  std::string session;
  int request = -1, hop = 0, turn = 0;
  bool wire = false;  // The real headers were or will be reported (hasExtraInfo).
  std::string job = {}, frame = {}, loader = {}, child = {};
  std::string Text() const {
    static const char* names[] = {"asks",
                                  "is redirected",
                                  "is answered",
                                  "gets data",
                                  "finishes",
                                  "fails",
                                  "sent headers",
                                  "received headers",
                                  "is held",
                                  "preflight asks",
                                  "preflight is answered",
                                  "preflight finishes",
                                  "shows a document",
                                  "is removed",
                                  "is shown elsewhere",
                                  "gets a process of its own",
                                  "worker opens",
                                  "closes",
                                  "crashes",
                                  "worker is destroyed",
                                  "needs a login"};
    std::string text = (session.empty() ? std::string("page") : session) + ": ";
    if (request >= 0)
      text += "request " + std::to_string(request + 1) + "." + std::to_string(hop) + ' ';
    if (!frame.empty()) text += "frame " + frame + ' ';
    if (!child.empty()) text += child + ' ';
    text += names[int(kind)];
    if (kind == Kind::Redirect || kind == Kind::Response)
      text += wire ? " (real headers promised)" : " (no real headers)";
    if (!loader.empty()) text += ' ' + loader;
    return text;
  }
};
// How a request is made. Fetch: by a document or a worker. Cors: a fetch with a preflight.
// Frame: a frame's navigation. Script: a dedicated worker's own script.
enum class Make { Fetch, Cors, Frame, Script };
struct Hop {
  bool told_asked = false;         // The engine has been given the event that starts it.
  bool wire = false;               // Its response promised real headers.
  bool sent = false, got = false;  // Those receipts reached the engine.
};
struct Asked {
  Make make;
  char owner;  // m: the page's document, i: the frame's, w: the worker.
  std::string session, network, frame, loader;  // Who reports it, and the session of its receipts.
  int hop = 0;
  // p: held by the interceptor, r: about to be sent, l: waits for a login, s: sent, a: answered,
  // x: over.
  char phase = 'r';
  char check = '-';  // The preflight: p held, r about to be sent, - none or done.
  char end = '-';    // f finished, e failed, g gone with whoever made it: nothing says so.
  std::string job, check_job;
  std::string holder;  // The session whose interceptor holds it: it can move while it is held.
  bool again = false;  // The browser can report a second time that a navigation was aborted.
  bool shown = false;  // A navigation whose document is shown, while the rest of it still loads.
  bool posts = false;  // It has a body that Chromium does not report with it.
  int logins = 0;
  char after_login = 's';  // r: what the cache kept asked for the login, so nothing was sent.
  int turn = 0;            // Redirects of a worker's script, which Chromium does not report.
  std::vector<Hop> hops = {Hop{}};
  std::string Native(int index) const {
    return make == Make::Script ? "W" : "r" + std::to_string(index);
  }
};
// What a scene is made of. Every member says how often something may happen.
struct Scene {
  const char* name;
  std::string asks;        // Requests in order: f/c by the page, F/C by the frame, w/v by the
                           // worker, n the frame's navigation, p the page's, s the worker's
                           // script, b/B/u a fetch with a body that has to be read.
  std::string start = "";  // i: a frame in the page, F: a frame with a process, W: a worker,
                           // r: a route is set, X: the worker is the frame's.
  int hops = 0;            // Redirects of each request.
  bool plain = false;      // Answers that promise no real headers (cached, made up).
  bool fails = false;      // The page or the network can end a request.
  bool leaves = false;     // The page's document is replaced.
  bool frame_leaves = false, removed = false, crashes = false, ends = false;
  bool route = false, unroute = false;  // The host sets and removes its route.
  std::string answers = "c";            // c continue, a abort, f fulfill.
  bool late = false;                    // Chromium's replies to commands take their time too.
  bool time = false;                    // Half a minute can pass while nothing is on its way.
  bool cancels = false;        // A document that goes can still report its requests as called off.
  int login = 0;               // The server asks who it is, up to so many times.
  bool answers_logins = true;  // As every page of the engine does, so that it intercepts always.
  int same = 9;                // From this hop on, redirects lead to the address they come from.
  bool returns = false;        // The page goes back to the document it left, kept as it was.
  bool early = false;          // The document of a frame's process is heard of after its requests.
  bool whole = false;          // Searched to the end: it is small enough.
  int about = -1;              // Only this request is redirected, and Seek follows it.
};
// The order in which one request was reported, in short: which report, and from which of the
// sessions that spoke of it (a the first, b the next).
class Orders {
 public:
  // The order so far of the request that this is about.
  std::string Note(const std::string& method, Dict data, const std::string& session) {
    static const std::map<std::string, std::string> names = {
        {"Network.requestWillBeSent", "asks"},
        {"Network.requestWillBeSentExtraInfo", "sent"},
        {"Network.responseReceivedExtraInfo", "got"},
        {"Network.responseReceived", "answer"},
        {"Network.loadingFinished", "end"},
        {"Network.loadingFailed", "fail"},
        {"Fetch.requestPaused", "held"},
        {"Fetch.authRequired", "login"}};
    const auto name = names.find(method);
    if (name == names.end()) return "";
    auto id = data->GetString("requestId").ToString();
    if (method == "Fetch.requestPaused") id = jobs_[id] = data->GetString("networkId").ToString();
    if (method == "Fetch.authRequired") id = jobs_[id];
    if (id.empty()) return "";
    auto& [sessions, text] = requests_[id];
    auto at = std::find(sessions.begin(), sessions.end(), session);
    if (at == sessions.end()) at = sessions.insert(sessions.end(), session);
    std::string token = name->second;
    if (data->HasKey("redirectResponse"))
      token = data->GetBool("redirectHasExtraInfo") ? "hop+" : "hop-";
    if (method == "Network.responseReceived") token += data->GetBool("hasExtraInfo") ? "+" : "-";
    text += (text.empty() ? "" : " ") + token + '@' + char('a' + (at - sessions.begin()));
    return text;
  }
  std::string Of(const std::string& id) const {
    const auto found = requests_.find(id);
    return found == requests_.end() ? "" : found->second.second;
  }
  std::vector<std::string> All() const {
    std::vector<std::string> out;
    for (const auto& [id, order] : requests_) out.push_back(order.second);
    return out;
  }

 private:
  std::map<std::string, std::pair<std::vector<std::string>, std::string>> requests_;
  std::map<std::string, std::string> jobs_;  // The interceptor's ids of them.
};
// Every order that a search or a walk came upon, with those they began with.
std::unordered_set<std::string> tried;

struct Step {
  std::string text;
  std::function<void()> run;
  std::string line = {};  // Of a report that arrives: the queue it waited in.
};

struct World {
  ~World() {
    leaving = true;
    engine.reset();
  }
  // The page that owns the class is half gone when that goes, so nothing may reach it then.
  void StillHere() const {
    if (!leaving) return;
    std::fprintf(stderr, "%s: the page is told something while it goes\n", scene.name);
    std::abort();
  }
  bool leaving = false;
  explicit World(const Scene& s) : scene(s) {
    engine = std::make_unique<Controls>(
        [this](const std::string& session, const std::string& method, Dict params,
               Controls::Result done) {
          StillHere();
          Command(session, method, params, std::move(done));
        },
        [this](Dict event) {
          StillHere();
          Hears(event);
        },
        [this](const std::string& error) { Wrong("the page is closed: " + error); }, [] {},
        [this] { return now; },
        [this](uint64_t body, size_t, size_t, std::span<const uint8_t>, bool canceled) {
          StillHere();
          // The host takes it with the event that names it, which comes after it.
          if (!canceled) bodies.insert(std::to_string(body));
          return true;
        });
    // An archive hears of preflights too, which the host is not told of.
    engine->SetObserver([this](Dict event) {
      if (!event->GetBool("suitecutPreflight") || event->GetString("event") != "requestfailed")
        return;
      const auto id = event->GetDictionary("request")->GetString("requestId").ToString();
      const auto a = std::find_if(asked.begin(), asked.end(), [&](const Asked& one) {
        return id == "check" + one.Native(Index(one));
      });
      if (a != asked.end() && a->phase == 'c')
        Wrong("the preflight of request " + std::to_string(Index(*a) + 1) +
              " is said to have failed");
    });
    engine->SetRequestBodyReader([this](const std::string& session, const std::string& request,
                                        double, Data data, std::function<void()> receipt) {
      const bool ends = !open.contains(session) || dying.contains(session);
      (ends ? unread : reads).push_back({session, request, std::move(data), std::move(receipt)});
    });
    open.insert("");
    if (scene.answers_logins)
      engine->SetAuthentication(
          [](Dict) {
            auto decision = CefDictionaryValue::Create();
            decision->SetString("response", "ProvideCredentials");
            decision->SetString("username", "u");
            decision->SetString("password", "p");
            return decision;
          },
          [](bool, const std::string&) {});
    engine->SessionAttached("");
    const auto has = [&](char c) { return scene.start.find(c) != std::string::npos; };
    if (has('r')) Route();
    engine->FrameDocument("main", page_loader, "");
    if (has('i') || has('F')) {
      frame = 'i';
      engine->FrameDocument("I", frame_loader, "");
    }
    Quiet();
    if (has('F')) {
      OpenFrame();
      Drain();
    }
    if (has('W') || has('X')) {
      worker_home = has('X') ? frame_session : "";
      OpenWorker(false);
      Drain();
    }
    said.clear();
  }

  const Scene scene;
  std::unique_ptr<Controls> engine;
  double now = 1000;
  std::string wrong;  // The first rule that was broken.
  std::string said;   // What the host was told by the last step, for a readable path.

  // Chromium.
  std::vector<Asked> asked;
  size_t next_ask = 0;
  // Sessions, those with the interceptor on, and those without a cache, as a route needs it.
  std::set<std::string> open, intercepted, uncached;
  std::set<std::string> dying;     // Closed, and the engine has not been told.
  char frame = '-', worker = '-';  // -: none, i or w: alive, c: crashed, x: gone.
  std::string frame_session, worker_home, page_loader = "main1", frame_loader = "frame1";
  int frame_document = 1, main_document = 1, frame_sessions = 0, jobs = 0, waits = 0;
  bool left = false, routed = false, unrouted = false;
  std::map<std::string, std::deque<Event>> lines;
  struct Reply {
    std::string session;
    bool ok;
    Controls::Result done;
  };
  std::deque<Reply> replies, unanswered;
  using Data = suitecut::NativeNetworkPostPreparation::Data;
  struct Read {
    std::string session, request;
    Data data;
    std::function<void()> receipt;
  };
  std::deque<Read> reads, unread;  // Bodies the engine asked for.
  std::set<std::string> bodies;    // Those the host was given apart from the events.
  int seconds = 0;
  std::string kept_loader;  // The document the page can go back to.
  std::vector<int> kept;    // What it was still asking for.

  // The host.
  struct Told {
    int request, hop, responses = 0, ends = 0;
    std::string error = {};
    bool sent = false, got = false;  // Its real headers were reported before the engine ended it.
  };
  std::map<std::string, Told> told;
  struct Held {
    std::string id, job;
    int request, hop;
  };
  std::vector<Held> held;
  std::set<std::string> held_once;
  std::map<int, std::pair<std::string, std::string>> asks_open;  // Owner -> action, request id.
  std::map<std::string, int> body_of;
  std::set<std::string> no_body, body_shown;  // By Chromium's id, and by the host's.
  int owners = 0;
  std::deque<std::function<void()>> soon;  // What the host does next, never inside an event.

  void Wrong(const std::string& what) {
    if (wrong.empty()) wrong = what;
  }
  void Push(const std::string& line, Event event) { lines[line].push_back(std::move(event)); }
  std::string Loader(char owner) const {
    return owner == 'm' ? page_loader : owner == 'i' ? frame_loader : "";
  }

  // ---- Chromium takes a command.
  Asked* Job(const std::string& job, bool& check) {
    for (auto& a : asked)
      if (a.phase != 'x') {
        if (a.phase == 'p' && a.job == job) {
          check = false;
          return &a;
        }
        if (a.check == 'p' && a.check_job == job) {
          check = true;
          return &a;
        }
      }
    return nullptr;
  }
  void Command(const std::string& session, const std::string& method, Dict params,
               Controls::Result done) {
    const bool ends = !open.contains(session) || dying.contains(session);
    bool ok = !ends;
    if (ok && method == "Fetch.enable") intercepted.insert(session);
    if (ok && method == "Network.setCacheDisabled") {
      if (params->GetBool("cacheDisabled"))
        uncached.insert(session);
      else
        uncached.erase(session);
    }
    if (ok && method == "Fetch.continueWithAuth") {
      const auto job = params->GetString("requestId").ToString();
      const auto a = std::find_if(asked.begin(), asked.end(), [&](const Asked& one) {
        return one.phase == 'l' && one.job == job;
      });
      ok = a != asked.end();
      if (ok) a->phase = a->after_login;
    }
    if (ok && method == "Fetch.disable") {
      intercepted.erase(session);
      for (auto& a : asked)
        if ((a.job.empty() ? a.network : a.holder) == session && a.phase != 'x') {
          if (a.phase == 'l') a.phase = a.after_login;
          if (a.phase == 'p') a.phase = 'r';
          if (a.check == 'p') a.check = 'r';
        }
    }
    if (ok && (method == "Fetch.continueRequest" || method == "Fetch.failRequest" ||
               method == "Fetch.fulfillRequest")) {
      bool check = false;
      auto* a = Job(params->GetString("requestId"), check);
      ok = a != nullptr;
      if (a && check) {
        a->check = method == "Fetch.continueRequest" ? 'r' : 'd';
        if (method == "Fetch.fulfillRequest") {
          Push("network", {Kind::CheckAnswered, a->network, Index(*a)});
          Push("network", {Kind::CheckDone, a->network, Index(*a)});
          Send(*a);
        } else if (method == "Fetch.failRequest")
          End(*a, 'e');
      } else if (a) {
        if (method == "Fetch.continueRequest")
          a->phase = 'r';
        else if (method == "Fetch.failRequest") {
          End(*a, 'e');
          a->again = a->make == Make::Frame;
        } else
          Answered(*a, false);
      }
    }
    // Nothing answers a session that is gone; the engine ends its commands with it.
    (ends ? unanswered : replies).push_back({session, ok, std::move(done)});
  }
  static bool Framed(char what) { return what == 'F' || what == 'C' || what == 'B' || what == 'n'; }
  static bool Working(char what) { return what == 'w' || what == 'v' || what == 'u'; }
  int Index(const Asked& a) const { return int(&a - asked.data()); }
  static std::string Line(const Asked& a) {
    return (a.make == Make::Frame && !a.shown) || (a.make == Make::Script && a.session != "W")
               ? "browser"
               : "renderer " + a.session;
  }

  static const char* Type(const Asked& a) {
    return a.make == Make::Frame ? "Document" : a.make == Make::Script ? "Script" : "Fetch";
  }

  // ---- The page and the network move.
  void Ask(char what) {
    Asked a;
    a.make = what == 'n' || what == 'p'                    ? Make::Frame
             : what == 's' || what == 'S'                  ? Make::Script
             : (what == 'c' || what == 'C' || what == 'v') ? Make::Cors
                                                           : Make::Fetch;
    a.owner = Framed(what) ? 'i' : Working(what) ? 'w' : 'm';
    a.posts = what == 'b' || what == 'B' || what == 'u';
    a.session = a.owner == 'i' ? frame_session : a.owner == 'w' ? "W" : "";
    a.network = a.owner == 'w' ? worker_home : a.session;
    a.frame = a.owner == 'i' ? "I" : "main";
    a.loader = what == 'n' || what == 'p'   ? "r" + std::to_string(asked.size())
               : what == 's' || what == 'S' ? ""
                                            : Loader(a.owner);
    if (what == 's') worker = 's';
    if (what == 'S') {
      // A service worker is there before its script, and reports the request for it.
      a.session = a.network = "W";
      OpenWorker(true);
    }
    // The browser calls off a navigation for a newer one, unless its document is about to show.
    if (a.make == Make::Frame) CallOff(a.owner, -1, false);
    asked.push_back(a);
    auto& made = asked.back();
    Push(Line(made), {Kind::Request, made.session, Index(made)});
    if (made.make == Make::Cors) {
      made.phase = 'c';
      if (intercepted.contains(made.network)) {
        made.check = 'p';
        made.check_job = "job" + std::to_string(++jobs);
        Push("interceptor", {.kind = Kind::Paused,
                             .session = made.network,
                             .request = Index(made),
                             .hop = -1,
                             .job = made.check_job});
      } else
        made.check = 'r';
      Push("network", {Kind::Check, made.network, Index(made)});
    } else
      Send(made);
  }
  // It goes with the document: what that asked for, and its own load.
  static bool Loads(const Asked& a, char owner) {
    return a.owner == owner && (a.make != Make::Frame || a.shown);
  }
  // A navigation that began after another was answered can outlive that one's document.
  bool Newer(const Asked& a, int than, char owner) const {
    return a.phase != 'x' && a.make == Make::Frame && !a.shown && a.owner == owner &&
           Index(a) > than;
  }
  void CallOff(char owner, int but, bool answered, bool keeps = false) {
    for (auto& a : asked)
      if (keeps && Newer(a, but, owner))
        continue;
      else if (a.phase != 'x' && a.make == Make::Frame && !a.shown && a.owner == owner &&
               Index(a) != but && (answered || a.phase != 'a'))
        End(a, 'e');
  }
  void Send(Asked& a) {
    a.check = a.make == Make::Cors ? 'd' : '-';
    if (intercepted.contains(a.network)) {
      a.phase = 'p';
      a.holder = a.network;
      a.job = "job" + std::to_string(++jobs);
      Push("interceptor", {.kind = Kind::Paused,
                           .session = a.network,
                           .request = Index(a),
                           .hop = a.hop,
                           .job = a.job});
    } else
      a.phase = 'r';
  }
  void Got(const Asked& a) {
    Push("network", {Kind::GotHeaders, a.network, Index(a), a.hop, a.turn});
  }
  void Answered(Asked& a, bool wire) {
    a.hops.back().wire = wire;
    a.phase = 'a';
    if (a.make == Make::Script && a.session != "W") {
      a.session = "W";
      OpenWorker(true);
    }
    Push(Line(a), {Kind::Response, a.session, Index(a), a.hop, 0, wire});
  }
  void End(Asked& a, char end) {
    a.phase = 'x';
    a.end = end;
    if (end == 'g') return;
    Push(Line(a), {end == 'f' ? Kind::Finished : Kind::Failed, a.session, Index(a), a.hop});
  }
  void Gone(const std::function<bool(const Asked&)>& which, bool said_so = false) {
    for (auto& a : asked)
      if (a.phase != 'x' && which(a)) End(a, said_so ? 'e' : 'g');
  }
  // The page's document goes, with its frames and workers. What it still reports of its own
  // requests comes after the new one is shown.
  void PageLeaves(const std::string& loader, int shown_by, bool cancels, bool keeps = false) {
    if (frame != '-' && frame != 'x') EndFrame('x');
    EndWorker();
    ++main_document;
    kept_loader = scene.returns && kept_loader.empty() ? page_loader : "gone";
    kept.clear();
    if (kept_loader == page_loader)
      for (const auto& a : asked)
        if (a.phase != 'x' && a.owner == 'm' && a.make == Make::Fetch) kept.push_back(Index(a));
    page_loader = loader;
    Push("renderer ", {.kind = Kind::Document, .session = "", .frame = "main", .loader = loader});
    // A navigation that has not arrived goes on, or is called off by the browser if this is not it.
    Gone([&](const Asked& a) { return Loads(a, 'm'); }, cancels);
    CallOff('m', shown_by, true, keeps);
  }
  void OpenFrame() {
    frame_session = "F" + std::to_string(++frame_sessions);
    Push("browser",
         {.kind = Kind::FrameOpens, .session = "", .frame = "I", .child = frame_session});
    open.insert(frame_session);
  }
  void OpenWorker(bool script) {
    worker = 'w';
    Push("browser",
         {.kind = Kind::WorkerOpens, .session = worker_home, .wire = script, .child = "W"});
    open.insert("W");
  }
  void Close(const std::string& session) {
    if (session.empty() || dying.contains(session) || !open.contains(session)) return;
    dying.insert(session);
    lines.erase("renderer " + session);
    Push("browser", {.kind = Kind::Closes, .session = "", .child = session});
  }
  void EndWorker() {
    if (worker == 'w') Close("W");
    if (worker == 'w' || worker == 's') {
      worker = 'x';
      Push("browser", {.kind = Kind::WorkerGone, .session = "", .child = "W"});
    }
    Gone([](const Asked& a) { return a.owner == 'w' || a.make == Make::Script; });
  }
  void EndFrame(char now_is) {
    Gone([](const Asked& a) { return a.owner == 'i'; });
    if (worker_home != "" && (worker == 'w')) EndWorker();
    if (!frame_session.empty()) Close(frame_session);
    frame_session.clear();
    frame = now_is;
  }

  // ---- The engine is told.
  Dict Headers(const std::string& of) const {
    auto headers = CefDictionaryValue::Create();
    headers->SetString("of", of);
    return headers;
  }
  static std::string Name(int request, int hop) {
    return std::to_string(request) + "." + std::to_string(hop);
  }
  // Whose headers they are.
  std::string Set(int request, int hop, int turn) const {
    return Name(request, hop) + (turn ? "t" + std::to_string(turn) : "");
  }
  std::string Url(int request, int hop) const {
    return "https://s.test/" + Name(request, std::min(hop, scene.same));
  }
  // Tells hops of one address apart.
  std::string Method(int request, int hop) const {
    return (asked[request].posts ? "POST" : "GET") + std::to_string(hop);
  }
  Orders orders;
  void Give(const std::string& method, Dict data, const std::string& session) {
    if (auto order = orders.Note(method, data, session); !order.empty()) tried.insert(order);
    engine->Event(method, data, session);
  }
  void Deliver(const std::string& line) {
    const auto event = lines.at(line).front();
    lines.at(line).pop_front();
    if (lines.at(line).empty()) lines.erase(line);
    const auto r = event.request;
    auto d = CefDictionaryValue::Create();
    if (r >= 0) d->SetString("requestId", asked[r].Native(r));
    const auto response = [&](int hop, const char* of) {
      auto value = CefDictionaryValue::Create();
      value->SetString("url", Url(r, hop));
      value->SetInt("status", 200);
      value->SetDictionary("headers", Headers(of + Name(r, hop)));
      return value;
    };
    switch (event.kind) {
      case Kind::Request:
      case Kind::Redirect: {
        auto& a = asked[r];
        a.hops[event.hop].told_asked = true;
        auto info = CefDictionaryValue::Create();
        info->SetString("url", Url(r, event.hop));
        info->SetString("method", Method(r, event.hop));
        if (a.posts) info->SetBool("hasPostData", true);
        info->SetDictionary("headers", Headers("p" + Name(r, event.hop)));
        d->SetDictionary("request", info);
        d->SetString("frameId", a.frame);
        d->SetString("loaderId", a.loader);
        d->SetString("type", Type(a));
        if (event.kind == Kind::Redirect) {
          d->SetDictionary("redirectResponse", response(event.hop - 1, "P"));
          d->SetBool("redirectHasExtraInfo", event.wire);
        }
        Give("Network.requestWillBeSent", d, event.session);
        break;
      }
      case Kind::Response:
        d->SetDictionary("response", response(event.hop, "P"));
        d->SetBool("hasExtraInfo", event.wire);
        d->SetString("frameId", asked[r].frame);
        d->SetString("type", Type(asked[r]));
        Give("Network.responseReceived", d, event.session);
        break;
      case Kind::Data:
        Give("Network.dataReceived", d, event.session);
        break;
      case Kind::Finished:
        Give("Network.loadingFinished", d, event.session);
        break;
      case Kind::Failed:
        d->SetString("errorText", "net::ERR_ABORTED");
        Give("Network.loadingFailed", d, event.session);
        break;
      case Kind::SentHeaders:
        if (event.turn == asked[r].turn) asked[r].hops[event.hop].sent = true;
        d->SetDictionary("headers", Headers("w" + Set(r, event.hop, event.turn)));
        Give("Network.requestWillBeSentExtraInfo", d, event.session);
        break;
      case Kind::GotHeaders:
        if (event.turn == asked[r].turn) asked[r].hops[event.hop].got = true;
        d->SetDictionary("headers", Headers("W" + Set(r, event.hop, event.turn)));
        Give("Network.responseReceivedExtraInfo", d, event.session);
        break;
      case Kind::Paused: {
        auto info = CefDictionaryValue::Create();
        info->SetString("url", Url(r, std::max(0, event.hop)));
        info->SetString("method", event.hop < 0 ? "OPTIONS" : Method(r, event.hop));
        if (asked[r].posts && event.hop >= 0) info->SetBool("hasPostData", true);
        auto headers = Headers("p" + Name(r, std::max(0, event.hop)));
        if (event.hop < 0) headers->SetString("Origin", "https://a.test");
        info->SetDictionary("headers", headers);
        d->SetDictionary("request", info);
        d->SetString("networkId", (event.hop < 0 ? "check" : "") + asked[r].Native(r));
        d->SetString("requestId", event.job);
        d->SetString("frameId", asked[r].frame);
        d->SetString("resourceType", "Fetch");
        Give("Fetch.requestPaused", d, event.session);
        break;
      }
      case Kind::Login: {
        auto info = CefDictionaryValue::Create();
        info->SetString("url", Url(r, event.hop));
        d->SetDictionary("request", info);
        auto challenge = CefDictionaryValue::Create();
        challenge->SetString("source", "Server");
        d->SetDictionary("authChallenge", challenge);
        d->SetString("requestId", event.job);
        Give("Fetch.authRequired", d, event.session);
        break;
      }
      case Kind::Check: {
        auto info = CefDictionaryValue::Create();
        info->SetString("url", Url(r, 0));
        info->SetString("method", "OPTIONS");
        info->SetDictionary("headers", Headers("check"));
        auto initiator = CefDictionaryValue::Create();
        initiator->SetString("type", "preflight");
        initiator->SetString("requestId", asked[r].Native(r));
        d->SetString("requestId", "check" + asked[r].Native(r));
        d->SetDictionary("request", info);
        d->SetDictionary("initiator", initiator);
        d->SetString("type", "Preflight");
        Give("Network.requestWillBeSent", d, event.session);
        break;
      }
      case Kind::CheckAnswered:
        d->SetString("requestId", "check" + asked[r].Native(r));
        d->SetDictionary("response", response(0, "check"));
        d->SetBool("hasExtraInfo", false);
        Give("Network.responseReceived", d, event.session);
        break;
      case Kind::CheckDone:
        d->SetString("requestId", "check" + asked[r].Native(r));
        Give("Network.loadingFinished", d, event.session);
        break;
      case Kind::Document:
        // As page/frames.cc does it: the frames of the old document go, then its requests.
        if (event.frame == "main" && frame_known) {
          frame_known = false;
          engine->FrameRemoved("I");
        }
        engine->FrameDocument(event.frame, event.loader, event.session);
        break;
      case Kind::Removed:
        frame_known = false;
        engine->FrameRemoved(event.frame);
        break;
      case Kind::Left:
        engine->FrameLeft(event.frame, event.session);
        break;
      case Kind::FrameOpens:
        engine->FrameSessionAttached(event.child, event.frame);
        engine->SessionAttached(event.child, [](bool, const std::string&) {});
        break;
      case Kind::WorkerOpens:
        // As worker_controller.inc does it. The target has the id of the script's request.
        engine->WorkerScriptAttached("W", event.session, "W", ScriptUrl());
        engine->SessionAttached("W", [](bool, const std::string&) {}, false);
        break;
      case Kind::Closes: {
        // As worker_session_retirement.inc does it.
        std::vector<Controls::Result> waiting;
        for (auto* queue : {&replies, &unanswered})
          for (auto it = queue->begin(); it != queue->end();)
            if (it->session == event.child) {
              waiting.push_back(std::move(it->done));
              it = queue->erase(it);
            } else
              ++it;
        engine->InterceptionSessionClosed(event.child);
        for (auto& done : waiting) done(false, "Target closed");
        for (auto* queue : {&reads, &unread})
          for (size_t i = 0; i < queue->size();)
            if ((*queue)[i].session == event.child)
              Answer(*queue, i, 'n');
            else
              ++i;
        engine->SessionDetached(event.child);
        open.erase(event.child);
        dying.erase(event.child);
        intercepted.erase(event.child);
        uncached.erase(event.child);
        // Nothing of a closed session is delivered any more, but for headers: those come on the
        // session that the frame has next.
        for (auto it = lines.begin(); it != lines.end();) {
          for (auto& e : it->second)
            if (e.session == event.child && frame != 'x' &&
                (e.kind == Kind::SentHeaders || e.kind == Kind::GotHeaders))
              e.session = frame_session;
          std::erase_if(it->second, [&](const Event& e) { return e.session == event.child; });
          it = it->second.empty() ? lines.erase(it) : std::next(it);
        }
        break;
      }
      case Kind::WorkerGone:
        engine->WorkerDestroyed("W");
        break;
      case Kind::Crashes:
        engine->SessionCrashed(event.session);
        break;
    }
  }
  bool frame_known = true;
  std::string ScriptUrl() const {
    for (size_t i = 0; i < asked.size(); ++i)
      if (asked[i].make == Make::Script) return Url(int(i), 0);
    return "https://s.test/worker";
  }

  // ---- The host is told.
  void Hears(Dict event) {
    const auto name = event->GetString("event").ToString();
    const auto info = event->GetDictionary("request");
    if (name == "routeexpired") {
      std::erase_if(held,
                    [&](const Held& h) { return h.id == event->GetString("routeId").ToString(); });
      return;
    }
    if (!info)
      return Wrong("the host is told " + name + " " + event->GetString("errorText").ToString());
    const auto id = info->GetString("id").ToString();
    const auto url = info->GetString("url").ToString();
    int request = -1, hop = -1;
    std::sscanf(url.c_str(), "https://s.test/%d", &request);
    const auto method = info->GetString("method").ToString();
    if (const auto digit = method.find_first_of("0123456789"); digit != std::string::npos)
      hop = std::stoi(method.substr(digit));
    said += (said.empty() ? "" : ", ") + name + " of " + std::to_string(request + 1) + "." +
            std::to_string(hop) + " (id " + id + ")";
    if (request < 0 || request >= int(asked.size()))
      return Wrong("the host is told of an unknown request");
    const auto headers = [&](Dict of, const char* plain, const char* wire, const char* what) {
      auto values = of ? of->GetDictionary("headers") : nullptr;
      const auto value = values ? values->GetString("of").ToString() : "";
      // A worker's script that ends in the middle of its redirects has those of the last one known.
      const auto known = told.find(id);
      bool right = value == plain + Name(request, hop);
      for (int turn = asked[request].turn; turn >= 0 && !right; --turn) {
        right = value == wire + Set(request, hop, turn);
        if (known != told.end() && known->second.responses) break;
      }
      if (!right)
        Wrong(std::string("request ") + std::to_string(request + 1) + "." + std::to_string(hop) +
              " is shown the " + what + " headers of another: " + value);
    };
    headers(info, "p", "w", "request");
    if (auto response = event->GetDictionary("response")) {
      headers(response, "P", "W", "response");
      if (response->GetString("url") != url) Wrong("a response is of another request: " + url);
    }
    const auto& posted = asked[request];
    for (const char* name : {"postData", "postDataBase64", "postDataBodyId"})
      if (info->HasKey(name) && !posted.posts) Wrong("a request without a body is shown one");
    if (info->HasKey("postData") &&
        info->GetString("postData") != "body of " + posted.Native(request))
      Wrong("request " + Name(request, hop) + " is shown the body of another");
    if (const auto body = info->GetString("postDataBodyId").ToString(); !body.empty()) {
      if (!bodies.contains(body)) Wrong("the host is told of a body it was not given");
      const auto of = body_of.emplace(body, request).first->second;
      if (of != request) Wrong("request " + Name(request, hop) + " is shown the body of another");
      soon.push_back([this, body] {
        engine->BodyAcknowledged(body, "received");
        engine->BodyAcknowledged(body, "taken");
      });
    }
    if (posted.posts && hop == posted.hop && !seconds && !waits &&
        !no_body.contains(posted.Native(request)) && info->GetBool("postDataUnavailable"))
      Wrong("the host is told that there is no body before Chromium said so");
    if (info->HasKey("postData") || info->HasKey("postDataBodyId"))
      body_shown.insert(id);
    else if (body_shown.contains(id))
      Wrong("the host is no longer shown the body of request " + Name(request, hop));
    if (info->GetString("requestId") != asked[request].Native(request))
      Wrong("the host is told a wrong native id");
    if (name == "route") {
      const auto route = event->GetDictionary("route")->GetString("id").ToString();
      if (!held_once.insert(Set(request, hop, asked[request].turn)).second)
        Wrong("the host is asked twice about request " + Name(request, hop));
      const auto known = told.find(id);
      if (id.starts_with("fetch:")) {
        for (const auto& [other, t] : told)
          if (t.request == request && t.hop == hop)
            Wrong("the host is asked about a request it knows by another id");
      } else if (known == told.end())
        Wrong("the host is asked about an id it was never told");
      else if (known->second.request != request || known->second.hop != hop)
        Wrong("the host is asked about hop " + std::to_string(hop) + " by the id of hop " +
              std::to_string(known->second.hop));
      else if (known->second.ends)
        Wrong("the host is asked about a request that is over");
      held.push_back({route, asked[request].job, request, hop});
      return;
    }
    if (name == "request") {
      for (const auto& [other, t] : told)
        if (t.request == request && t.hop == hop) Wrong("a request is told twice");
      if (!told.emplace(id, Told{request, hop}).second) Wrong("an id is used twice");
      // The host asks for all there is to know at once.
      soon.push_back([this, id] {
        for (const char* action : {"requestHeaders", "responseHeaders", "response", "finished"})
          Inquire(id, action);
      });
      return;
    }
    const auto known = told.find(id);
    if (known == told.end())
      return Wrong("the host is told " + name + " of an id it does not know");
    auto& t = known->second;
    if (t.request != request || t.hop != hop) return Wrong("an id now means another request");
    if (name == "requestupdated") return;
    if (t.ends) return Wrong("the host is told " + name + " after the end");
    if (name == "response") {
      if (++t.responses > 1) Wrong("the host is told two responses");
      return;
    }
    ++t.ends;
    const auto& a = asked[request];
    if (name == "requestfailed") {
      t.error = event->GetString("errorText").ToString();
      // Unless it was redirected already. The engine cannot know whether it was if it was not
      // held.
      t.sent = scene.answers_logins && !a.holder.empty() && hop == a.hop && a.hops[hop].sent;
      t.got = hop == a.hop && a.hops[hop].got;
      // The report of its real end can be lost with its session, so that only its own error
      // text has to be true. Any other says that the request is over, and it has to be.
      const bool lost = a.end != 'f' || !open.contains(a.session) || dying.contains(a.session);
      if (t.error == "net::ERR_ABORTED" ? hop < a.hop || a.end != 'e' : a.phase != 'x' || !lost)
        Wrong("request " + Name(request, hop) + " is said to have failed (" + t.error + ")");
    } else if (hop == a.hop) {
      if (a.end != 'f' && a.end != 'g')
        Wrong("request " + Name(request, hop) + " is said to have finished");
      // The body is read from the session it names.
      if (info->GetString("session") != a.session)
        Wrong("request " + Name(request, hop) + " is said to be in another session than it is");
    }
  }
  void Inquire(const std::string& id, const std::string& action, std::string* answer = nullptr) {
    auto config = CefDictionaryValue::Create();
    config->SetString("action", action);
    config->SetString("requestId", id);
    const int owner = ++owners;
    asks_open[owner] = {action, id};
    engine->Command(
        owner, config,
        [this, owner, answer](bool ok, const std::string& error, const std::string& json) {
          if (!asks_open.erase(owner)) Wrong("the host is answered twice");
          if (answer) *answer = ok ? json : "error: " + error;
        });
  }
  void Host(Dict config) {
    engine->Command(++owners, config, [](bool, const std::string&, const std::string&) {});
  }
  void Route() {
    routed = true;
    auto config = CefDictionaryValue::Create();
    config->SetString("action", "registerRoute");
    config->SetString("registrationId", "all");
    config->SetString("url", "**");
    config->SetInt("times", 0);
    Host(config);
  }

  // ---- After every step.
  void Quiet() {
    while (!soon.empty() || (!replies.empty() && !scene.late)) {
      if (!soon.empty()) {
        auto run = std::move(soon.front());
        soon.pop_front();
        run();
      } else
        Answer();
    }
  }
  void Answer() {
    auto reply = std::move(replies.front());
    replies.pop_front();
    reply.done(reply.ok, reply.ok ? "" : "Invalid InterceptionId.");
  }
  // t: a text, b: bytes that travel apart from the events, n: there is none to give.
  void Answer(std::deque<Read>& queue, size_t index, char what) {
    auto read = std::move(queue[index]);
    queue.erase(queue.begin() + long(index));
    const auto text = "body of " + read.request;
    if (what == 'n') no_body.insert(read.request);
    if (what == 'n')
      read.data(false, {}, false, "No post data available for the request");
    else
      read.data(true, {text.begin(), text.end()}, what == 't', "");
    if (read.receipt) read.receipt();
  }
  bool Ready(const std::string& line) const {
    const auto& event = lines.at(line).front();
    // The browser reports a navigation up to its answer before the renderer is given it.
    if (line != "browser" && (event.kind == Kind::Document || event.kind == Kind::Finished ||
                              event.kind == Kind::Failed))
      for (const auto& [other, events] : lines)
        if (other == "browser")
          for (const auto& e : events)
            if (e.request >= 0 &&
                (e.request == event.request ||
                 (event.kind == Kind::Document && event.loader == asked[e.request].loader)))
              return false;
    // A session reports nothing before the engine knows it.
    return event.session.empty() || View::Sessions(*engine).contains(event.session);
  }
  void Drain() {
    while (!lines.empty()) {
      const auto line = std::find_if(lines.begin(), lines.end(),
                                     [&](const auto& row) { return Ready(row.first); });
      if (line == lines.end()) return;
      Deliver(line->first);
      Quiet();
    }
    while (!replies.empty()) {
      Answer();
      Quiet();
    }
    while (!reads.empty()) {
      Answer(reads, 0, 't');
      Quiet();
    }
  }

  // Everything that can happen next.
  std::vector<Step> Steps() {
    std::vector<Step> out;
    const auto add = [&](std::string text, std::function<void()> run) {
      out.push_back({std::move(text), std::move(run)});
    };
    for (const auto& [line, events] : lines)
      if (Ready(line))
        add("told   " + events.front().Text(), [this, name = line] { Deliver(name); }),
            out.back().line = line;
    if (scene.late && !replies.empty())
      add("told   the reply to a command", [this] { Answer(); }), out.back().line = "replies";
    for (size_t i = 0; i < reads.size(); ++i)
      for (const char what : {'t', 'b', 'n'})
        add("told   " +
                std::string(what == 'n'   ? "there is no"
                            : what == 't' ? "the"
                                          : "the binary") +
                " body of " + reads[i].request,
            [this, i, what] { Answer(reads, i, what); }),
            out.back().line = "bodies";
    if (!reads.empty() && !seconds)
      add("time   more than a second passes", [this] {
        ++seconds;
        engine->Tick(now);
        now += 1500;
        engine->Tick(now);
        if (View::Waiting(*engine) > 1) Wrong("a slow body keeps other reports from the host");
      });
    for (size_t i = 0; i < held.size(); ++i)
      for (const char what : scene.answers) {
        const auto name = Name(held[i].request, held[i].hop);
        add(std::string("host   ") +
                (what == 'c'   ? "continues "
                 : what == 'a' ? "aborts "
                               : "fulfills ") +
                name,
            [this, i, what] {
              auto config = CefDictionaryValue::Create();
              config->SetString("action", what == 'c'   ? "continue"
                                          : what == 'a' ? "abort"
                                                        : "fulfill");
              config->SetString("routeId", held[i].id);
              if (what == 'a') config->SetString("errorReason", "Failed");
              if (what == 'f') config->SetInt("status", 200);
              held.erase(held.begin() + i);
              Host(config);
            });
      }
    if (scene.route && !routed) add("host   sets a route", [this] { Route(); });
    if (scene.unroute && routed && !unrouted)
      add("host   removes its route", [this] {
        unrouted = true;
        auto config = CefDictionaryValue::Create();
        config->SetString("action", "removeRoute");
        config->SetString("registrationId", "all");
        Host(config);
      });
    if (next_ask < scene.asks.size()) {
      const char what = scene.asks[next_ask];
      const bool framed = Framed(what), working = Working(what);
      const bool can = framed
                           ? (frame == 'i' && Known(frame_session)) || (frame == 'c' && what == 'n')
                       : working ? worker == 'w' && Known("W")
                                 : (what != 's' && what != 'S') || worker == '-';
      if (can)
        add(std::string("page   ") +
                (framed    ? "frame "
                 : working ? "worker "
                           : "") +
                (what == 'n'   ? "navigates"
                 : what == 's' ? "starts a worker"
                               : "asks") +
                " (request " + std::to_string(asked.size() + 1) + ")",
            [this, what] {
              ++next_ask;
              Ask(what);
            });
      else if (framed ? frame == 'x' : worker == 'x')
        add("page   never makes request " + std::to_string(asked.size() + 1),
            [this] { next_ask = scene.asks.size(); });
    }
    for (size_t i = 0; i < asked.size(); ++i) {
      const auto& a = asked[i];
      if (a.again)
        add("browser says again that request " + std::to_string(i + 1) + " failed", [this, i] {
          asked[i].again = false;
          Push("browser", {Kind::Failed, asked[i].session, int(i), asked[i].hop});
        });
      if (a.phase == 'x') continue;
      const auto name = "request " + std::to_string(i + 1) + "." + std::to_string(a.hop);
      if (a.phase == 'c' && a.check == 'r')
        add("server answers the preflight of " + name, [this, i] {
          Push("network", {Kind::CheckAnswered, asked[i].network, int(i)});
          Push("network", {Kind::CheckDone, asked[i].network, int(i)});
          Send(asked[i]);
        });
      const auto redirect = [this, i](bool wire) {
        auto& r = asked[i];
        r.hops.back().wire = wire;
        // Chromium never reports the redirect of a worker's script.
        ++r.hop;
        r.hops.push_back({});
        Push(Line(r), {Kind::Redirect, r.session, int(i), r.hop, 0, wire});
        Send(r);
      };
      const auto answer = [this, i](bool wire) { Answered(asked[i], wire); };
      const bool more = a.hop < scene.hops && a.make != Make::Script &&
                        (scene.about < 0 || int(i) == scene.about);
      if ((a.phase == 's' || (a.phase == 'r' && scene.plain)) && a.logins < scene.login &&
          !a.job.empty() && intercepted.contains(a.holder))
        add((a.phase == 's' ? "server" : "cache ") + (" asks for a login for " + name), [this, i] {
          asked[i].after_login = std::exchange(asked[i].phase, 'l');
          ++asked[i].logins;
          Push("interceptor", {.kind = Kind::Login,
                               .session = asked[i].holder,
                               .request = int(i),
                               .hop = asked[i].hop,
                               .job = asked[i].job});
        });
      if (a.phase == 'r') {
        add("page   sends " + name, [this, i] {
          asked[i].phase = 's';
          Push("network",
               {Kind::SentHeaders, asked[i].network, int(i), asked[i].hop, asked[i].turn});
        });
        if (scene.plain) {
          if (more) add("cache  redirects " + name, [redirect] { redirect(false); });
          add("cache  answers " + name, [answer] { answer(false); });
        }
      }
      if (a.phase == 's') {
        if (more)
          add("server redirects " + name, [this, i, redirect] {
            Got(asked[i]);
            redirect(true);
          });
        add("server answers " + name, [this, i, answer] {
          Got(asked[i]);
          answer(true);
        });
        if (a.make == Make::Script && a.turn < scene.hops)
          add("server redirects " + name + ", which is not reported", [this, i] {
            Got(asked[i]);
            ++asked[i].turn;
            asked[i].hops.back() = {.told_asked = asked[i].hops.back().told_asked};
            Send(asked[i]);
          });
        if (scene.fails && a.make != Make::Script) {
          add("server answers " + name + ", and the page may not have it", [this, i] {
            Got(asked[i]);
            End(asked[i], 'e');
          });
          if (a.make == Make::Fetch)
            add("server answers " + name + ", and only its end is told", [this, i] {
              Got(asked[i]);
              End(asked[i], 'f');
            });
        }
      }
      if (a.phase == 'a' && (a.make != Make::Frame || a.shown))
        add("server ends " + name, [this, i] { End(asked[i], 'f'); });
      // The page can hear of a service worker's script more than once.
      if (a.phase == 'a' && a.make == Make::Script && a.network == "W")
        for (const int times : {1, 2})
          add("server ends " + name + ", and the browser says so too" +
                  (times > 1 ? ", twice" : ""),
              [this, i, times] {
                for (int n = 0; n < times; ++n)
                  Push("browser", {Kind::Finished, "", int(i), asked[i].hop});
                End(asked[i], 'f');
              });
      if (scene.fails && a.phase == 'a' && a.make == Make::Script)
        add("page   finds that " + name + " is no script", [this, i] { End(asked[i], 'e'); });
      const bool fails = scene.fails && a.phase != 'x' && a.phase != 'a';
      if ((a.phase == 'a' || fails) && a.make == Make::Frame && !a.shown) {
        // The document that asked for nothing yet is shown, by this process or by another. One
        // that says what went wrong has the id of the navigation that failed.
        const auto finish = [this, i](bool error) {
          auto& r = asked[i];
          r.shown = true;
          if (error) Push(Line(r), {Kind::Finished, r.session, int(i), r.hop});
        };
        const auto show = [this, i, finish](bool other, bool error, bool keeps) {
          if (error) End(asked[i], 'e');
          // The old document's worker goes with it. Its requests are over, and nothing says so.
          if (!worker_home.empty()) EndWorker();
          CallOff('i', int(i), true, keeps);
          Gone([i, keeps, this](const Asked& r) {
            return r.owner == 'i' && Index(r) != int(i) && !(keeps && Newer(r, int(i), 'i'));
          });
          frame_loader = asked[i].loader;
          frame = 'i';
          if (other) {
            const auto old = std::exchange(frame_session, "");
            if (old.empty()) {
              OpenFrame();
              // Headers that are still to come of what it had asked for come there too.
              if (const auto network = lines.find("network"); network != lines.end())
                for (auto& e : network->second)
                  if ((e.kind == Kind::SentHeaders || e.kind == Kind::GotHeaders) &&
                      e.session.empty() && asked[size_t(e.request)].owner == 'i' &&
                      asked[size_t(e.request)].make != Make::Frame)
                    e.session = frame_session;
              Push("renderer ", {.kind = Kind::Left, .session = "", .frame = "I"});
            } else
              Close(old);
            // What goes on is reported by the process that shows the frame now, and nothing holds
            // it when the session that did is closed.
            for (auto& a : asked)
              if (Newer(a, int(i), 'i')) {
                a.session = a.network = frame_session;
                if (!old.empty() && a.holder == old) {
                  if (a.phase == 'l') a.phase = a.after_login;
                  if (a.phase == 'p') a.phase = 'r';
                  a.job.clear();
                }
              }
          }
          auto& r = asked[i];
          r.session = r.network = frame_session;
          Push(
              scene.early && other && !frame_session.empty() ? "document of " + frame_session
                                                             : "renderer " + frame_session,
              {.kind = Kind::Document, .session = frame_session, .frame = "I", .loader = r.loader});
          finish(error);
        };
        const auto what = (fails ? "an error for " : "") + name;
        const bool newer = std::any_of(asked.begin(), asked.end(), [&](const Asked& other) {
          return Newer(other, int(i), a.owner);
        });
        for (const bool keeps : {false, true}) {
          if (keeps && !newer) break;
          const std::string also = keeps ? ", and the newer navigation goes on" : "";
          if (a.owner == 'm') {
            for (const bool cancels : {false, true})
              if (!cancels || scene.cancels)
                add("page   shows " + what + (cancels ? " and calls off the old requests" : "") +
                        also,
                    [this, i, cancels, fails, keeps, finish] {
                      left = true;
                      if (fails) End(asked[i], 'e');
                      PageLeaves(asked[i].loader, int(i), cancels, keeps);
                      finish(fails);
                    });
          } else {
            if (frame == 'i')
              add("page   shows " + what + " in the same process" + also,
                  [show, fails, keeps] { show(false, fails, keeps); });
            add("page   shows " + what + " in another process" + also,
                [show, fails, keeps] { show(true, fails, keeps); });
          }
        }
      }
      if (scene.fails) {
        add("page   calls " + name + " off", [this, i] {
          End(asked[i], 'e');
          if (asked[i].make == Make::Script) EndWorker();
        });
      }
    }
    if (scene.leaves && !left)
      for (const bool cancels : {false, true})
        if (!cancels || scene.cancels)
          add(std::string("page   shows another document") +
                  (cancels ? " and calls off the old requests" : ""),
              [this, cancels] {
                left = true;
                PageLeaves("main" + std::to_string(main_document + 1), -1, cancels);
              });
    if (!kept_loader.empty() && kept_loader != "gone")
      add("page   goes back", [this] {
        const auto again = kept;
        PageLeaves(kept_loader, -1, false);
        // What it had asked for goes on, though its end was told when the page was left.
        for (const int i : again) {
          Push("renderer ", {Kind::Response, "", i, asked[i].hop});
          Push("renderer ", {Kind::Finished, "", i, asked[i].hop});
        }
      });
    if (scene.frame_leaves && frame == 'i' && frame_document == 1)
      add("page   frame shows another document", [this] {
        if (!worker_home.empty()) EndWorker();
        Gone([](const Asked& a) { return Loads(a, 'i'); });
        ++frame_document;
        frame_loader = "frame" + std::to_string(frame_document);
        Push("renderer " + frame_session, {.kind = Kind::Document,
                                           .session = frame_session,
                                           .frame = "I",
                                           .loader = Loader('i')});
      });
    if (scene.removed && (frame == 'i' || frame == 'c'))
      add("page   removes the frame", [this] {
        EndFrame('x');
        Push("renderer ", {.kind = Kind::Removed, .session = "", .frame = "I"});
      });
    if (scene.crashes && frame == 'i' && !frame_session.empty())
      add("page   the frame's process dies", [this] {
        Gone([](const Asked& a) { return Loads(a, 'i'); });
        if (!worker_home.empty()) EndWorker();
        frame = 'c';
        // Noticed when its channel closes, after what it still said.
        Push("renderer " + frame_session, {.kind = Kind::Crashes, .session = frame_session});
      });
    if (scene.ends && worker == 'w') add("page   ends the worker", [this] { EndWorker(); });
    if (View::LetsGo(*engine)) add("time   the engine's timer runs", [this] { engine->Tick(now); });
    if (scene.time && lines.empty() && replies.empty() && reads.empty() && !waits)
      add("time   half a minute passes", [this] {
        ++waits;
        Wait();
      });
    return out;
  }
  bool Known(const std::string& session) const {
    return session.empty() ||
           (View::Sessions(*engine).contains(session) && !dying.contains(session));
  }
  void Wait() {
    now += 31000;
    engine->Tick(now);
  }

  // ---- When nothing is on its way. This uses the world up.
  void Settle() {
    if ((View::Holds(*engine) || View::Logins(*engine)) &&
        std::all_of(asked.begin(), asked.end(),
                    [](const Asked& a) { return a.phase == 'x' && a.hops[0].told_asked; }) &&
        // One that was reported after its frame was gone still has half a minute.
        std::all_of(told.begin(), told.end(), [](const auto& t) { return t.second.ends > 0; }))
      return Wrong(std::string("every request is over and the engine still ") +
                   (View::Holds(*engine) ? "holds a preflight" : "waits for a login"));
    // A host that is still asked something answers, or the engine answers for it.
    for (int i = 0; i < 2; ++i) {
      Wait();
      Quiet();
      Drain();
    }
    if (!wrong.empty()) return;
    bool alive = false;
    for (size_t r = 0; r < asked.size(); ++r) {
      const auto& a = asked[r];
      const auto name = std::to_string(r + 1);
      if (a.phase == 'p' || a.phase == 'l' || a.check == 'p')
        if (a.phase != 'x') return Wrong("request " + name + " is held for good");
      if (a.phase != 'x') alive = true;
      bool abandoned = false;  // The engine ended it: what is reported later is not told.
      for (int hop = 0; hop < int(a.hops.size()); ++hop) {
        const auto of = "request " + name + "." + std::to_string(hop);
        const Told* t = nullptr;
        std::string id;
        for (const auto& [key, value] : told)
          if (value.request == int(r) && value.hop == hop) {
            t = &value;
            id = key;
          }
        if (!a.hops[hop].told_asked || abandoned) continue;
        abandoned = t && !t->error.empty() && t->error != "net::ERR_ABORTED";
        if (!t) return Wrong(of + " is never told to the host");
        const bool over = hop < a.hop || a.phase == 'x';
        if (over && !t->ends)
          return Wrong(of + " is over and the host is never told" +
                       (a.end == 'g' ? " (Chromium does not say so)" : ""));
        if (!over && t->ends) return Wrong(of + " is not over and the host is told so");
        if (!over) continue;
        // The headers that were really sent and received, if Chromium reported them. Once the
        // engine has ended a request it hears no more of it, but for a worker's: the parent goes
        // on and brings what is left.
        const bool rest =
            !abandoned || (scene.answers_logins && !a.holder.empty() && hop == a.hop &&
                           a.owner == 'w' && t->error == "Target closed");
        std::string sent, got;
        Inquire(id, "requestHeaders", &sent);
        Inquire(id, "responseHeaders", &got);
        if ((rest ? a.hops[hop].sent : t->sent) &&
            sent.find("\"w" + Set(int(r), hop, a.turn) + '"') == std::string::npos)
          return Wrong(of + " loses the headers that were really sent: " + sent);
        if ((rest ? a.hops[hop].got : t->got) && a.hops[hop].wire && t->responses &&
            got.find("\"W" + Set(int(r), hop, a.turn) + '"') == std::string::npos)
          return Wrong(of + " loses the headers that really came: " + got);
      }
    }
    for (const auto& [owner, ask] : asks_open) {
      const auto t = told.find(ask.second);
      if (t != told.end() && t->second.ends)
        return Wrong("the host's question about " + ask.first + " is never answered");
    }
    const bool routes = routed && !unrouted;
    for (const auto& session : open) {
      if (routes != uncached.contains(session) && (routes || !alive))
        return Wrong(std::string("a route is ") + (routes ? "" : "not ") + "set and " +
                     (session.empty() ? "the page" : session) + (routes ? " has a" : " has no") +
                     " cache");
      if (session == "W") continue;
      if (scene.answers_logins && !intercepted.contains(session))
        return Wrong("nothing answers logins in " + (session.empty() ? "the page" : session));
      if (routes && !intercepted.contains(session))
        return Wrong("a route is set and " + (session.empty() ? "the page" : session) +
                     " is not intercepted");
      if (!routes && !scene.answers_logins && !alive && intercepted.contains(session))
        return Wrong("no route is set and " + (session.empty() ? "the page" : session) +
                     " is still intercepted");
    }
    if (!alive)
      if (const auto left_over = View::Leftovers(*engine); !left_over.empty())
        return Wrong("every request is over and the engine keeps:" + left_over);
    for (const auto& session : View::FrameSessions(*engine))
      if (!open.contains(session)) return Wrong("the engine keeps a frame session that closed");
  }

  std::string Key() const {
    std::ostringstream out;
    for (const auto& a : asked) {
      out << int(a.make) << a.owner << a.session << a.hop << a.phase << a.check << a.end << a.job
          << a.check_job << a.logins << a.after_login << a.holder << a.again << a.shown << a.turn;
      for (const auto& h : a.hops) out << h.told_asked << h.wire << h.sent << h.got;
      out << ';';
    }
    out << next_ask << page_loader << frame_loader << ' ' << frame << worker << frame_session
        << frame_document << main_document << waits << left << routed << unrouted << frame_known
        << jobs;
    for (const auto& s : intercepted) out << 'i' << s;
    for (const auto& s : uncached) out << 'c' << s;
    for (const auto& s : dying) out << 'd' << s;
    for (const auto& s : open) out << 'o' << s;
    for (const auto& [line, events] : lines) {
      out << '{' << line;
      for (const auto& e : events)
        out << int(e.kind) << e.session << e.request << e.hop << e.turn << e.wire << e.job
            << e.loader << e.child << ',';
      out << '}';
    }
    for (const auto& r : replies) out << 'r' << r.session << r.ok;
    for (const auto& r : unanswered) out << 'z' << r.session;
    for (const auto& r : reads) out << 'B' << r.session << r.request;
    for (const auto& r : unread) out << 'Z' << r.session << r.request;
    out << seconds << bodies.size() << kept_loader;
    for (const auto& id : no_body) out << 'n' << id;
    for (const auto& id : body_shown) out << 's' << id;
    for (const int i : kept) out << 'k' << i;
    for (const auto& [id, t] : told)
      out << 't' << id << ':' << t.request << t.hop << t.responses << t.ends;
    for (const auto& h : held) out << 'h' << h.id;
    for (const auto& n : held_once) out << 'H' << n;
    for (const auto& [owner, ask] : asks_open) out << 'a' << ask.first << ask.second;
    out << '#' << View::Text(*engine);
    return out.str();
  }
};

struct Print {
  uint64_t a, b;
  bool operator==(const Print&) const = default;
};
struct PrintHash {
  size_t operator()(const Print& p) const { return p.a; }
};
Print Of(const std::string& key) {
  uint64_t a = 1469598103934665603ULL, b = 0x9E3779B97F4A7C15ULL;
  for (const unsigned char c : key) {
    a = (a ^ c) * 1099511628211ULL;
    b = (b + c) * 0xD6E8FEB86659FD93ULL;
    b ^= b >> 32;
  }
  return {a, b};
}
// Two failures of one kind: numbers aside.
std::string Shape(std::string why) {
  std::string out;
  for (const char c : why)
    if (std::isdigit(static_cast<unsigned char>(c))) {
      if (out.empty() || out.back() != '#') out += '#';
    } else
      out += c;
  return out;
}
struct Result {
  size_t states = 0, steps = 0, ends = 0;
  size_t met = 0;  // How many different states the walks came to.
  std::map<std::string, std::pair<size_t, std::vector<std::string>>> wrong;  // Count, a path.
  bool all = true;
};

using Path = std::vector<uint8_t>;
std::unique_ptr<World> Walk(const Scene& scene, const Path& path, std::vector<std::string>* text) {
  auto world = std::make_unique<World>(scene);
  for (const auto index : path) {
    auto steps = world->Steps();
    world->said.clear();
    steps.at(index).run();
    world->Quiet();
    if (text)
      text->push_back(steps[index].text +
                      (world->said.empty() ? "" : "\n             host hears " + world->said));
  }
  return world;
}

// Breadth first, so that the path of the first failure of a kind is a shortest one.
Result Explore(const Scene& scene, size_t limit) {
  Result result;
  std::unordered_set<Print, PrintHash> seen;
  std::deque<Path> next{{}};
  seen.insert(Of(World(scene).Key()));
  const auto fail = [&](const Path& path, const std::string& why) {
    auto& entry = result.wrong[Shape(why)];
    if (entry.first++) return;
    std::vector<std::string> text;
    Walk(scene, path, &text);
    text.push_back("=> " + why);
    entry.second = std::move(text);
  };
  while (!next.empty()) {
    if (seen.size() > limit) {
      result.all = false;
      break;
    }
    const auto path = std::move(next.front());
    next.pop_front();
    auto world = Walk(scene, path, nullptr);
    ++result.states;
    const auto count = world->Steps().size();
    if (world->lines.empty() && world->replies.empty() && world->reads.empty()) {
      ++result.ends;
      world->Settle();
      if (!world->wrong.empty()) fail(path, world->wrong);
      if (count) world = Walk(scene, path, nullptr);
    }
    for (size_t i = 0; i < count; ++i) {
      if (!world) world = Walk(scene, path, nullptr);
      auto steps = world->Steps();
      steps[i].run();
      world->Quiet();
      ++result.steps;
      auto longer = path;
      longer.push_back(uint8_t(i));
      if (!world->wrong.empty())
        fail(longer, world->wrong);
      else if (seen.insert(Of(world->Key())).second)
        next.push_back(std::move(longer));
      world.reset();
    }
  }
  return result;
}

// What a real page can show of one request: Seek leads these to an order of the first.
// The first that can is taken, and one that cannot takes the longest: the cheap ones come first.
const std::vector<Scene> kSought = {
    {.name = "a fetch", .asks = "f", .plain = true, .fails = true},
    {.name = "a navigation", .asks = "n", .start = "i", .plain = true, .fails = true},
    {.name = "a worker's fetch", .asks = "w", .start = "W", .fails = true, .ends = true},
    {.name = "a worker's script", .asks = "s", .plain = true, .fails = true, .ends = true},
    {.name = "a service worker's script", .asks = "S", .plain = true, .fails = true, .ends = true},
    {.name = "a login", .asks = "f", .plain = true, .fails = true, .login = 4},
    {.name = "a navigation's login",
     .asks = "n",
     .start = "i",
     .plain = true,
     .fails = true,
     .login = 4},
    {.name = "a routed script",
     .asks = "s",
     .start = "r",
     .fails = true,
     .ends = true,
     .answers = "cf"},
    {.name = "a worker's routed fetch",
     .asks = "w",
     .start = "rW",
     .fails = true,
     .ends = true,
     .answers = "cf"},
    {.name = "a navigation that outlives a process",
     .asks = "nn",
     .start = "F",
     .fails = true,
     .about = 1},
    {.name = "a frame that leaves", .asks = "Fn", .start = "F", .fails = true, .about = 0},
    {.name = "a frame that moves", .asks = "Fn", .start = "i", .fails = true, .about = 0},
    {.name = "a routed navigation", .asks = "n", .start = "ri", .fails = true, .answers = "ca"},
    {.name = "a navigation that outlives another",
     .asks = "nn",
     .start = "i",
     .fails = true,
     .about = 1},
    {.name = "a worker whose frame leaves", .asks = "wn", .start = "FX", .fails = true, .about = 0},
    {.name = "a fetch that is not held",
     .asks = "f",
     .plain = true,
     .fails = true,
     .answers_logins = false},
};
// Whether the first request of a scene can be reported in this order. States that a search takes
// for one can have come about in different orders, so it does not note all that it covers.
bool Seek(const Scene& scene, const std::string& order, std::string& wrong) {
  using Found = std::pair<size_t, Path>;  // How much of the order is behind it.
  const auto later = [](const Found& a, const Found& b) {
    return a.first != b.first ? a.first < b.first : a.second.size() > b.second.size();
  };
  std::priority_queue<Found, std::vector<Found>, decltype(later)> next(later);
  std::unordered_set<Print, PrintHash> seen;
  next.push({0, {}});
  while (!next.empty() && seen.size() < 20000) {
    const auto path = next.top().second;
    next.pop();
    auto world = Walk(scene, path, nullptr);
    const auto count = world->Steps().size();
    for (size_t i = 0; i < count; ++i) {
      if (!world) world = Walk(scene, path, nullptr);
      auto steps = world->Steps();
      steps[i].run();
      world->Quiet();
      const int about = std::max(0, scene.about);
      const auto so_far = int(world->asked.size()) > about
                              ? world->orders.Of(world->asked[size_t(about)].Native(about))
                              : "";
      if (!world->wrong.empty()) {
        wrong = world->wrong;
        return false;
      }
      if (so_far == order) return true;
      if (order.compare(0, so_far.size(), so_far) == 0 &&
          seen.insert(Of(world->Key() + so_far)).second) {
        auto longer = path;
        longer.push_back(uint8_t(i));
        next.push({so_far.size(), std::move(longer)});
      }
      world.reset();
    }
  }
  return false;
}

// Follows a path by what its steps are called, leaving out what cannot happen, and says what goes
// wrong. A path can be followed after steps were taken out of it.
std::string Follow(const Scene& scene, const std::vector<std::string>& path,
                   std::vector<std::string>* text) {
  World world(scene);
  for (const auto& name : path) {
    auto steps = world.Steps();
    const auto step =
        std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.text == name; });
    if (step == steps.end()) continue;
    world.said.clear();
    step->run();
    world.Quiet();
    if (text)
      text->push_back(name + (world.said.empty() ? "" : "\n             host hears " + world.said));
    if (!world.wrong.empty()) return world.wrong;
  }
  if (world.lines.empty() && world.replies.empty()) world.Settle();
  return world.wrong;
}
struct Sizes {
  size_t limit = 0, walks = 0;
  uint64_t seed = 1;
  std::string only = {};
  double seconds = 0;  // Walks stop then, however many were asked for.
  size_t seeds = 1;    // Every scene that is walked is walked with so many seeds, side by side.
  // What walks do beyond choosing evenly. 1: they lean, 2: they leave things out, 4: they go on
  // from where earlier ones came to something new. Less than all of it only to compare.
  unsigned walker = 7;
};
struct Dice {
  uint64_t state;
  explicit Dice(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ULL + 1) {}
  size_t operator()(size_t below) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return size_t((state >> 11) % below);
  }
};
// What takes most of a scene away.
bool Ends(const std::string& text) {
  for (const char* what : {"removes the frame", "process dies", "shows another", "ends the worker"})
    if (text.find(what) != std::string::npos) return true;
  return false;
}
// How readily each thing happens in one walk. A walk that chooses evenly among all that can happen
// is like every other: no queue falls far behind another, and the engine has heard nearly all of
// one thing when the next happens. So a walk leans its own way, and can change its mind.
struct Leanings {
  size_t moves = 1, ends = 0;
  std::map<std::string, size_t> lines;  // 0: its reports arrive when nothing else can happen.
  void Draw(Dice& dice) {
    static constexpr size_t kMoves[] = {1, 1, 4, 16};
    moves = kMoves[dice(4)];
    const size_t ending[] = {0, 0, 1, moves};
    ends = ending[dice(4)];
    lines.clear();
  }
  size_t For(const Step& step, Dice& dice) {
    if (step.line.empty()) return Ends(step.text) ? ends : moves;
    static constexpr size_t kHow[] = {0, 1, 1, 4, 16};
    const auto [known, is_new] = lines.try_emplace(step.line, 0);
    if (is_new) known->second = kHow[dice(5)];
    return known->second;
  }
};
// A walk's own scene. With everything a scene allows, most walks end its requests early and much
// alike. Each thing is left out of one walk in three, so that the rest gets further.
Scene Less(Scene scene, Dice& dice, std::string& without) {
  const std::pair<bool Scene::*, const char*> may[] = {
      {&Scene::plain, "plain"},       {&Scene::fails, "fails"},     {&Scene::leaves, "leaves"},
      {&Scene::removed, "removed"},   {&Scene::crashes, "crashes"}, {&Scene::ends, "ends"},
      {&Scene::unroute, "unroute"},   {&Scene::time, "time"},       {&Scene::cancels, "cancels"},
      {&Scene::returns, "returns"},   {&Scene::route, "route"},     {&Scene::late, "late"},
      {&Scene::frame_leaves, "frame_leaves"}};
  for (const auto& [member, name] : may)
    if (scene.*member && !dice(3)) scene.*member = false, without += std::string(" ") + name;
  for (const auto& [member, name] :
       {std::pair{&Scene::hops, "hops"}, std::pair{&Scene::login, "login"}})
    if (scene.*member > 0 && !dice(3))
      scene.*member = int(dice(size_t(scene.*member))), without += std::string(" ") + name;
  for (const char answer : {'a', 'f'})
    if (scene.answers.find(answer) != std::string::npos && !dice(3)) {
      std::erase(scene.answers, answer);
      without += std::string(" answer ") + answer;
    }
  return scene;
}
// Random paths from start to end. The searches above stop at a size; these go all the way.
Result Wander(const Scene& whole, const Sizes& sizes, uint64_t seed) {
  Result result;
  result.all = false;
  Dice dice(seed);
  const auto began = std::chrono::steady_clock::now();
  std::unordered_set<Print, PrintHash> met;
  // Paths to states that no walk before had come to, the latest of them.
  std::deque<std::vector<std::string>> far;
  for (size_t walk = 0; walk < sizes.walks; ++walk) {
    if (sizes.seconds &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() >
            sizes.seconds)
      break;
    // One walk in four chooses evenly, and one in four has all of the scene.
    const bool even = !(sizes.walker & 1) || !dice(4);
    std::string without;
    const Scene scene = (sizes.walker & 2) && dice(4) ? Less(whole, dice, without) : whole;
    World world(scene);
    std::vector<std::string> path;
    std::string why;
    size_t new_at = 0;
    const auto took = [&](const std::string& name) {
      path.push_back(name);
      world.Quiet();
      ++result.steps;
      why = world.wrong;
      if (why.empty() && met.insert(Of(world.Key())).second) new_at = path.size();
    };
    // One walk in three goes on from where an earlier one came to something new.
    if ((sizes.walker & 4) && !far.empty() && !dice(3))
      for (const auto& name : far[dice(far.size())]) {
        auto steps = world.Steps();
        const auto step =
            std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.text == name; });
        if (step == steps.end()) continue;
        step->run();
        took(name);
        if (!why.empty()) break;
      }
    Leanings leanings;
    leanings.Draw(dice);
    // About once in so many steps it leans another way: what was held back arrives all at once.
    const size_t turn = dice(2) ? 0 : size_t{8} << dice(4);
    // Of walks that choose evenly, some hear of things at once and some late.
    const size_t patience = dice(4);
    while (why.empty()) {
      auto steps = world.Steps();
      if (steps.empty()) break;
      size_t pick = 0;
      if (even) {
        pick = dice(steps.size());
        for (size_t i = 0; i < patience && steps[pick].text.starts_with("told"); ++i)
          pick = dice(steps.size());
        // What takes most of the scene away comes late, or little would be left to happen.
        if (Ends(steps[pick].text) && dice(6) && steps.size() > 1) continue;
      } else {
        if (turn && !dice(turn)) leanings.Draw(dice);
        std::vector<size_t> weights(steps.size());
        size_t all = 0;
        for (size_t i = 0; i < steps.size(); ++i) all += weights[i] = leanings.For(steps[i], dice);
        if (!all) weights.assign(steps.size(), 1), all = steps.size();
        for (size_t at = dice(all); at >= weights[pick]; ++pick) at -= weights[pick];
      }
      const auto name = steps[pick].text;
      steps[pick].run();
      took(name);
      // Everything has arrived: is it right as it stands?
      if (why.empty() && world.lines.empty() && world.replies.empty() && world.reads.empty() &&
          !dice(4))
        why = Follow(scene, path, nullptr);
    }
    ++result.ends;
    if (why.empty()) {
      world.Settle();
      why = world.wrong;
    }
    if (why.empty()) {
      if ((sizes.walker & 4) && new_at) {
        path.resize(new_at);
        far.push_back(std::move(path));
        if (far.size() > 256) far.pop_front();
      }
      continue;
    }
    auto& entry = result.wrong[Shape(why)];
    if (entry.first++) continue;
    // One pass forward, and again from the start as long as a pass drops something.
    for (size_t i = 0, dropped = 0; i < path.size() || dropped;) {
      if (i >= path.size()) {
        i = dropped = 0;
        continue;
      }
      auto shorter = path;
      shorter.erase(shorter.begin() + long(i));
      if (Shape(Follow(scene, shorter, nullptr)) == Shape(why)) {
        path = std::move(shorter);
        ++dropped;
      } else
        ++i;
    }
    why = Follow(scene, path, &entry.second);
    entry.second.push_back("=> " + why);
    entry.second.push_back("   walk " + std::to_string(walk + 1) + " of seed " + std::to_string(seed) +
                           (without.empty() ? "" : ", without" + without));
  }
  result.met = met.size();
  return result;
}

const std::vector<Scene> kScenes = {
    {.name = "one fetch",
     .asks = "f",
     .hops = 2,
     .plain = true,
     .fails = true,
     .leaves = true,
     .time = true},
    {.name = "two fetches",
     .asks = "ff",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .cancels = true},
    {.name = "the page navigates", .asks = "fpf", .hops = 1, .fails = true, .cancels = true},
    {.name = "the page navigates twice", .asks = "ppf", .fails = true},
    {.name = "a routed page navigates",
     .asks = "fpf",
     .start = "r",
     .unroute = true,
     .late = true,
     .cancels = true},
    {.name = "a page with a frame navigates", .asks = "Fp", .start = "F", .hops = 1, .fails = true},
    {.name = "a page with a worker navigates",
     .asks = "wp",
     .start = "W",
     .hops = 1,
     .fails = true},
    {.name = "a routed fetch",
     .asks = "f",
     .start = "r",
     .hops = 1,
     .plain = true,
     .fails = true,
     .leaves = true,
     .unroute = true,
     .answers = "caf",
     .late = true,
     .time = true},
    {.name = "a route is set and removed",
     .asks = "ff",
     .route = true,
     .unroute = true,
     .late = true},
    {.name = "two logins in a row", .asks = "f", .late = true, .login = 2, .whole = true},
    {.name = "a login after a while",
     .asks = "f",
     .fails = true,
     .time = true,
     .login = 1,
     .whole = true},
    {.name = "the page leaves at a login", .asks = "f", .leaves = true, .login = 1, .whole = true},
    {.name = "a preflight beside a request", .asks = "fc", .start = "r", .fails = true},
    {.name = "a fetch that needs a login",
     .asks = "f",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .late = true,
     .time = true,
     .login = 2},
    {.name = "a routed fetch without logins",
     .asks = "f",
     .start = "r",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .unroute = true,
     .late = true,
     .time = true,
     .answers_logins = false},
    {.name = "a preflight without logins",
     .asks = "c",
     .start = "r",
     .fails = true,
     .leaves = true,
     .unroute = true,
     .late = true,
     .answers_logins = false},
    {.name = "a page comes back",
     .asks = "fff",
     .fails = true,
     .leaves = true,
     .time = true,
     .returns = true},
    {.name = "a routed page comes back",
     .asks = "ff",
     .start = "r",
     .leaves = true,
     .late = true,
     .returns = true},
    {.name = "a redirect to itself",
     .asks = "f",
     .start = "r",
     .hops = 2,
     .fails = true,
     .leaves = true,
     .late = true,
     .same = 0},
    {.name = "a route is set during redirects",
     .asks = "f",
     .hops = 2,
     .route = true,
     .same = 0,
     .whole = true},
    {.name = "a frame navigates on", .asks = "nn", .start = "F", .whole = true},
    {.name = "a frame goes during a cached redirect",
     .asks = "n",
     .start = "i",
     .hops = 1,
     .plain = true,
     .leaves = true,
     .whole = true},
    {.name = "a worker ends during a cached redirect",
     .asks = "w",
     .start = "W",
     .hops = 1,
     .plain = true,
     .ends = true,
     .whole = true},
    {.name = "a cached redirect without logins",
     .asks = "w",
     .start = "W",
     .hops = 1,
     .plain = true,
     .ends = true,
     .answers_logins = false,
     .whole = true},
    {.name = "a frame navigates on in another process",
     .asks = "nn",
     .start = "i",
     .fails = true,
     .whole = true},
    {.name = "a frame leaves after a redirect",
     .asks = "n",
     .start = "i",
     .hops = 1,
     .leaves = true,
     .same = 0,
     .whole = true},
    {.name = "a routed frame navigates on",
     .asks = "nn",
     .start = "rF",
     .hops = 1,
     .fails = true,
     .answers = "ca",
     .late = true},
    {.name = "a frame leaves the page's process", .asks = "Fn", .start = "i"},
    {.name = "a frame asks before its document",
     .asks = "nFF",
     .start = "i",
     .fails = true,
     .removed = true,
     .time = true,
     .early = true},
    {.name = "a frame's document is late", .asks = "nF", .start = "i", .time = true, .early = true},
    {.name = "a post", .asks = "bf", .hops = 1, .fails = true, .leaves = true, .time = true},
    {.name = "two posts", .asks = "bfb", .fails = true},
    {.name = "a routed post",
     .asks = "b",
     .start = "r",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .unroute = true,
     .late = true,
     .time = true},
    {.name = "a worker's post", .asks = "uw", .start = "W", .fails = true, .ends = true},
    {.name = "a frame's post",
     .asks = "BF",
     .start = "F",
     .hops = 1,
     .fails = true,
     .removed = true,
     .crashes = true},
    {.name = "a frame posts and navigates",
     .asks = "Bn",
     .start = "F",
     .fails = true,
     .removed = true},
    {.name = "a preflight", .asks = "c", .hops = 1, .fails = true, .leaves = true, .time = true},
    {.name = "a routed preflight",
     .asks = "c",
     .start = "r",
     .fails = true,
     .leaves = true,
     .unroute = true,
     .answers = "caf",
     .late = true,
     .time = true},
    {.name = "a worker",
     .asks = "sw",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .ends = true,
     .time = true},
    {.name = "a routed worker",
     .asks = "w",
     .start = "rW",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .ends = true,
     .unroute = true,
     .late = true},
    {.name = "a service worker's script",
     .asks = "Sw",
     .plain = true,
     .fails = true,
     .ends = true,
     .whole = true},
    {.name = "a worker's script from the cache",
     .asks = "sw",
     .hops = 1,
     .plain = true,
     .fails = true,
     .ends = true},
    {.name = "a worker's preflight",
     .asks = "v",
     .start = "rW",
     .fails = true,
     .ends = true,
     .unroute = true,
     .whole = true},
    {.name = "a frame",
     .asks = "FF",
     .start = "i",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .frame_leaves = true,
     .removed = true},
    {.name = "a frame with a process",
     .asks = "FF",
     .start = "F",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .frame_leaves = true,
     .removed = true,
     .crashes = true},
    {.name = "a routed frame",
     .asks = "F",
     .start = "rF",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .frame_leaves = true,
     .removed = true,
     .crashes = true,
     .unroute = true,
     .late = true},
    {.name = "a frame navigates",
     .asks = "n",
     .start = "i",
     .hops = 1,
     .plain = true,
     .fails = true,
     .leaves = true,
     .removed = true,
     .time = true},
    {.name = "a frame navigates twice",
     .asks = "nFn",
     .start = "i",
     .fails = true,
     .removed = true},
    {.name = "a frame comes back",
     .asks = "FnF",
     .start = "F",
     .fails = true,
     .removed = true,
     .crashes = true},
    {.name = "a routed frame navigates",
     .asks = "Fn",
     .start = "rF",
     .fails = true,
     .removed = true,
     .unroute = true,
     .late = true},
    {.name = "a frame's worker",
     .asks = "w",
     .start = "FX",
     .hops = 1,
     .fails = true,
     .leaves = true,
     .removed = true,
     .ends = true},
    {.name = "a worker whose frame navigates",
     .asks = "wn",
     .start = "FX",
     .hops = 1,
     .fails = true,
     .about = 0},
    {.name = "a frame's routed worker",
     .asks = "w",
     .start = "rFX",
     .fails = true,
     .removed = true,
     .ends = true,
     .unroute = true,
     .late = true},
};
std::string Contents(const std::filesystem::path& path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), {}};
}

// ---- Recordings of real pages (record.py), several to a file.
struct Line {
  std::string what, session;
  Dict data;
};
std::vector<Line> Parse(const std::string& text) {
  std::vector<Line> out;
  std::istringstream in(text);
  for (std::string row; std::getline(in, row);) {
    const auto one = row.find(' '), two = row.find(' ', one + 1);
    const auto value = CefParseJSON(row.substr(two + 1), JSON_PARSER_RFC);
    if (one == std::string::npos || two == std::string::npos || !value) return {};
    const auto session = row.substr(one + 1, two - one - 1);
    out.push_back({row.substr(0, one), session == "-" ? "" : session, value->GetDictionary()});
  }
  return out;
}
std::string Text(Dict data, const char* name) { return data->GetString(name).ToString(); }
// What the class says or sends, as far as a recording keeps it.
std::string Said(Dict event) {
  const auto request = event->GetDictionary("request");
  const auto of = request ? request : event;
  return "says " + Text(event, "event") + ' ' + Text(of, "id") + ' ' + Text(of, "url") + " in " +
         Text(of, "session") + ' ' + Text(event, "errorText");
}
std::string Sent(const std::string& session, const std::string& method, Dict params) {
  return "sends " + method + ' ' + (params ? Text(params, "requestId") : "") + " to " + session;
}
// Gives a new class all that the engine's was given, in the same order. It has to say and send
// the same after each.
std::string Replay(const std::vector<Line>& lines, Orders& orders) {
  std::vector<std::string> did;
  std::map<std::string, Controls::Result> asked;
  std::set<std::string> at_once;  // Commands that were answered before anything else happened.
  for (size_t i = 0; i + 1 < lines.size(); ++i)
    if (lines[i].what == "sends" && lines[i + 1].what == "replied" &&
        Text(lines[i].data, "number") == Text(lines[i + 1].data, "number"))
      at_once.insert(Text(lines[i].data, "number"));
    else if (lines[i].what == "reads" && lines[i + 1].what == "read" &&
             Text(lines[i].data, "number") == Text(lines[i + 1].data, "number"))
      at_once.insert("read " + Text(lines[i].data, "number"));
  std::string broken;
  int numbers = 0, reads = 0;
  double now = 0;
  bool going = false;  // The page itself closes: nothing is asked of the class any more.
  std::map<std::string, World::Data> bodies;
  const auto body = [](Dict read, const World::Data& data) {
    data(Text(read, "ok") == "1", std::vector<uint8_t>(std::stoul(Text(read, "size")), 'x'),
         Text(read, "text") == "1", "");
  };
  Controls engine(
      [&](const std::string& session, const std::string& method, Dict params,
          Controls::Result done) {
        did.push_back(Sent(session, method, params));
        const auto number = std::to_string(++numbers);
        if (!at_once.contains(number)) {
          asked[number] = std::move(done);
          return;
        }
        for (const auto& line : lines)
          if (line.what == "replied" && Text(line.data, "number") == number)
            return done(Text(line.data, "ok") == "1", Text(line.data, "error"));
      },
      [&](Dict event) { did.push_back(Said(event)); },
      [&](const std::string& error) { broken = "the page is closed: " + error; }, [] {},
      [&] { return now; },
      [](uint64_t, size_t, size_t, std::span<const uint8_t>, bool) { return true; });
  engine.SetRequestReads(true);
  engine.SetRequestBodyReader([&](const std::string& session, const std::string& request, double,
                                  World::Data data, std::function<void()>) {
    did.push_back("reads " + request + " of " + session);
    const auto number = std::to_string(++reads);
    if (!at_once.contains("read " + number)) {
      bodies[number] = std::move(data);
      return;
    }
    for (const auto& line : lines)
      if (line.what == "read" && Text(line.data, "number") == number) return body(line.data, data);
  });
  int owners = 0;
  for (size_t i = 0; i < lines.size();) {
    const auto& [what, session, data] = lines[i];
    did.clear();
    if (what == "attached" || what == "attached-network-only")
      engine.SessionAttached(session, [](bool, const std::string&) {}, what == "attached");
    else if (what == "logins")
      engine.SetAuthentication(
          [](Dict) {
            auto decision = CefDictionaryValue::Create();
            decision->SetString("response", "Default");
            return decision;
          },
          [](bool, const std::string&) {});
    else if (what == "worker-script")
      engine.WorkerScriptAttached(Text(data, "requestId"), Text(data, "parent"), session,
                                  Text(data, "url"));
    else if (what == "worker-destroyed")
      engine.WorkerDestroyed(Text(data, "requestId"));
    else if (what == "frame-session")
      engine.FrameSessionAttached(session, Text(data, "frameId"));
    else if (what == "frame-document")
      engine.FrameDocument(Text(data, "frameId"), Text(data, "loaderId"), session);
    else if (what == "frame-left")
      engine.FrameLeft(Text(data, "frameId"), session);
    else if (what == "frame-removed")
      engine.FrameRemoved(Text(data, "frameId"));
    else if (what == "crashed")
      engine.SessionCrashed(session);
    else if (what == "closing")
      engine.InterceptionSessionClosed(session);
    else if (what == "detached")
      engine.SessionDetached(session);
    else if (what == "time")
      engine.Tick(now = std::stod(Text(data, "now")));
    else if (what == "clock")
      now = std::stod(Text(data, "now"));
    else if (what == "body")
      engine.BodyAcknowledged(Text(data, "number"), Text(data, "stage"));
    else if (what == "read") {
      if (auto read = bodies.extract(Text(data, "number")); !read.empty())
        body(data, read.mapped());
    } else if (what == "command") {
      // Which instance of the class it was meant for: another then.
      auto config = data->Copy(false);
      config->Remove("callbackScope");
      config->Remove("callbackToken");
      engine.Command(++owners, config, [](bool, const std::string&, const std::string&) {});
    } else if (what == "replied") {
      if (Text(data, "error") == "Native page is closed") going = true;
      if (auto reply = asked.extract(Text(data, "number")); !reply.empty())
        reply.mapped()(Text(data, "ok") == "1", Text(data, "error"));
    } else if (what.starts_with("Network.") || what.starts_with("Fetch.")) {
      orders.Note(what, data, session);
      engine.Event(what, data->Copy(false), session);
    } else
      return "line " + std::to_string(i + 1) + ": what is " + what + "?";
    if (going) return "";
    if (!broken.empty()) return "line " + std::to_string(i + 1) + ": " + broken;
    // What came of it, up to the next thing the engine was told.
    const auto line = std::to_string(i + 1) + " (" + what + ")";
    std::vector<std::string> want;
    for (++i; i < lines.size(); ++i) {
      const auto& next = lines[i];
      if (next.what == "says")
        want.push_back(Said(next.data));
      else if (next.what == "sends")
        want.push_back(Sent(next.session, Text(next.data, "method"), next.data));
      else if (next.what == "reads")
        want.push_back("reads " + Text(next.data, "requestId") + " of " + next.session);
      else if (!(next.what == "replied" && at_once.contains(Text(next.data, "number"))) &&
               !(next.what == "read" && at_once.contains("read " + Text(next.data, "number"))))
        break;
    }
    // Several requests that end together do so in the order of their ids, which are renamed.
    std::sort(want.begin(), want.end());
    std::sort(did.begin(), did.end());
    if (want != did) {
      std::string text = "line " + line + ": the engine";
      for (const auto& w : want) text += "\n      " + w;
      text += "\n    and this";
      for (const auto& d : did) text += "\n      " + d;
      return text;
    }
  }
  return "";
}

// Too large to search. Only walked.
Scene Everything(const char* name, const char* asks, const char* start) {
  return {.name = name,
          .asks = asks,
          .start = start,
          .hops = 2,
          .plain = true,
          .fails = true,
          .leaves = true,
          .frame_leaves = true,
          .removed = true,
          .crashes = true,
          .ends = true,
          .route = true,
          .unroute = true,
          .answers = "ccaf",
          .late = true,
          .time = true,
          .cancels = true,
          .login = 2,
          .same = asks[0] == 'c' || asks[0] == 'u' ? 0 : 9,
          .returns = true,
          .early = asks[0] == 'B'};
}
const std::vector<Scene> kWalked = {
    Everything("everything on a page", "fcbfpfcbf", ""),
    Everything("everything on a routed page", "cbpfbcpf", "r"),
    Everything("everything in a frame", "FCnBFnCBnF", "i"),
    Everything("everything in a routed frame", "BnCFnBpb", "rF"),
    Everything("everything in a worker", "fswvuwbpf", ""),
    Everything("everything in a routed worker", "uvbwvwpf", "rW"),
    Everything("everything in a frame's worker", "wBvunFwbp", "rFX"),
};
// ---- Everything together.
// What the test does each time. `explore` goes further.
constexpr size_t kLimit = 1500, kWalks = 1500;
struct Checked {
  std::string name, row, wrong;
  Result result;
};
// Each scene in a process of its own: they run side by side, and the class shares some state
// between its instances. What they tried comes back in files.
std::vector<Checked> Check(const Sizes& sizes) {
  std::vector<Scene> scenes = kScenes;
  if (sizes.walks) scenes.insert(scenes.end(), kWalked.begin(), kWalked.end());
  const auto walked = scenes.begin() + long(kScenes.size());
  std::vector<Checked> out;
  std::map<pid_t, size_t> running;
  const auto folder =
      std::filesystem::temp_directory_path() / ("network-order-" + std::to_string(getpid()));
  std::filesystem::create_directory(folder);
  std::vector<bool> ended;
  const auto wait = [&] {
    int status = 0;
    const auto child = running.extract(waitpid(-1, &status, 0));
    if (!child.empty()) ended[child.mapped()] = WIFEXITED(status) && !WEXITSTATUS(status);
  };
  const size_t cores = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
  std::fflush(stdout);
  for (size_t again = 0; again < sizes.seeds; ++again)
  for (auto scene = scenes.begin(); scene != scenes.end(); ++scene) {
    if (!sizes.only.empty() && std::string(scene->name).find(sizes.only) == std::string::npos)
      continue;
    // The search is the same whatever the seed: only walks are worth doing again.
    if (again && (!sizes.walks || scene->whole)) continue;
    if (running.size() >= cores) wait();
    const auto file = (folder / std::to_string(out.size())).string();
    out.push_back({.name = scene->name + (again ? ", seed " + std::to_string(sizes.seed + again)
                                                : std::string()),
                   .row = "",
                   .wrong = "",
                   .result = {}});
    ended.push_back(false);
    const pid_t pid = fork();
    if (pid) {
      running[pid] = out.size() - 1;
      continue;
    }
    const auto began = std::chrono::steady_clock::now();
    Result result;
    result.all = false;
    if (sizes.limit && !again && scene < walked)
      result = Explore(*scene, scene->whole ? SIZE_MAX : sizes.limit);
    if (sizes.walks && !result.all) {
      auto more = Wander(*scene, sizes, sizes.seed + again);
      result.steps += more.steps;
      result.ends += more.ends;
      result.met = more.met;
      for (auto& [shape, found] : more.wrong) result.wrong.try_emplace(shape, std::move(found));
    }
    const auto took =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::ofstream(file) << result.states << ' ' << result.steps << ' ' << result.ends << ' '
                        << result.met << ' ' << result.all << ' ' << result.wrong.size() << ' '
                        << took << '\n';
    std::ofstream wrong(file + ".wrong");
    for (const auto& [shape, found] : result.wrong) {
      wrong << "    " << found.first << " x " << shape << '\n';
      for (const auto& line : found.second) wrong << "        " << line << '\n';
    }
    std::ofstream orders(file + ".orders");
    for (const auto& order : tried) orders << order << '\n';
    orders.close();
    wrong.close();
    _exit(0);
  }
  while (!running.empty()) wait();
  for (size_t i = 0; i < out.size(); ++i) {
    const auto file = (folder / std::to_string(i)).string();
    std::ifstream numbers(file);
    size_t wrong = 0;
    double took = 0;
    auto& r = out[i].result;
    numbers >> r.states >> r.steps >> r.ends >> r.met >> r.all >> wrong >> took;
    out[i].wrong = Contents(file + ".wrong");
    if (!ended[i] || !numbers) out[i].wrong += "    the scene did not end\n";
    std::ifstream orders(file + ".orders");
    for (std::string order; std::getline(orders, order);) tried.insert(order);
    char row[240];
    std::snprintf(row, sizeof row, "%-32s %8zu states %9zu steps %8zu ends %8zu walked to %6.1fs%s",
                  out[i].name.c_str(), r.states, r.steps, r.ends, r.met, took,
                  r.all ? "  all of it" : "");
    out[i].row = row;
  }
  std::filesystem::remove_all(folder);
  return out;
}

struct Recorded {
  size_t recordings = 0, lines = 0, requests = 0, sought = 0;
  std::map<std::string, std::string> orders;  // An order, and where it was seen.
  std::vector<std::string> wrong;
};
Recorded ReplayAll(const std::filesystem::path& folder) {
  Recorded out;
  std::vector<std::filesystem::path> files;
  for (const auto& file : std::filesystem::directory_iterator(folder)) files.push_back(file);
  std::sort(files.begin(), files.end());
  for (const auto& file : files) {
    const auto text = Contents(file);
    for (size_t at = 0, number = 1; at < text.size(); ++number) {
      const auto end = std::min(text.find("\n\n", at), text.size());
      const auto lines = Parse(text.substr(at, end - at));
      at = end + 2;
      const auto where = file.filename().string() + ", recording " + std::to_string(number);
      Orders orders;
      const auto why = lines.empty() ? "cannot be read" : Replay(lines, orders);
      ++out.recordings;
      out.lines += lines.size();
      if (!why.empty()) out.wrong.push_back(where + ", " + why);
      for (const auto& order : orders.All()) {
        ++out.requests;
        out.orders.try_emplace(order, where);
      }
    }
  }
  return out;
}
// Orders that real pages showed and nothing here tried: what this test takes Chromium to do is
// not what it does.
std::vector<std::string> Untried(Recorded& seen) {
  std::vector<std::string> out;
  for (const auto& [order, where] : seen.orders) {
    if (tried.contains(order)) continue;
    ++seen.sought;
    const bool login = order.find("login") != std::string::npos;
    const bool moves = order.find("@b") != std::string::npos;
    // Once its session is gone, nobody says that a request was redirected again. What shows it is
    // that headers are sent a second time for the last hop that is known.
    int hops = 0, sent = 0;
    bool unsaid = false;
    std::istringstream reports(order);
    for (std::string report; reports >> report;) {
      if (report.starts_with("hop")) ++hops, sent = 0;
      if (report.starts_with("sent") && ++sent > 1) unsaid = moves && !login;
    }
    std::string wrong;
    const auto shows = [&](Scene scene) {
      const std::string start = scene.start, asks = scene.asks;
      if (login != (scene.login > 0) || (moves && start.empty() && asks == "f")) return false;
      scene.hops = hops;
      return Seek(scene, order, wrong);
    };
    hops += unsaid;
    bool shown = std::any_of(kSought.begin(), kSought.end(), shows);
    if (!shown && unsaid && wrong.empty()) {
      --hops;
      shown = std::any_of(kSought.begin(), kSought.end(), shows);
    }
    if (!shown) out.push_back(order + "   (" + where + ")" + (wrong.empty() ? "" : ": " + wrong));
  }
  return out;
}
// ---- The spec.
std::string Pad(const std::string& text, size_t width) {
  return text + std::string(width - std::min(width, text.size()), ' ');
}
std::string Table(const std::vector<std::vector<std::string>>& rows) {
  std::vector<size_t> widths(rows[0].size());
  for (const auto& row : rows)
    for (size_t i = 0; i < row.size(); ++i) widths[i] = std::max(widths[i], row[i].size());
  std::string out;
  for (size_t r = 0; r < rows.size(); ++r) {
    for (size_t i = 0; i < widths.size(); ++i) out += "| " + Pad(rows[r][i], widths[i]) + ' ';
    out += "|\n";
    if (r) continue;
    for (const auto width : widths) out += "| " + std::string(width, '-') + ' ';
    out += "|\n";
  }
  return out + '\n';
}
void Require(bool ok, const std::string& what) {
  if (ok) return;
  std::printf("the spec: %s\n", what.c_str());
  std::exit(1);
}
// What the page does, then every report of it: how the host is told that request 1 ended.
std::string Ending(const Scene& scene, const std::vector<std::string>& moves) {
  World world(scene);
  for (const auto& move : moves) {
    auto steps = world.Steps();
    const auto step =
        std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.text == move; });
    Require(step != steps.end(), std::string(scene.name) + ": cannot " + move);
    step->run();
    world.Quiet();
    world.Drain();
  }
  world.Drain();
  Require(world.wrong.empty(), world.wrong);
  for (const auto& [id, t] : world.told)
    if (t.request == 0 && t.ends)
      return t.error.empty() ? "`requestfinished`" : "`requestfailed`, " + t.error;
  return "not told";
}
std::string Endings() {
  const Scene page{
      .name = "page", .asks = "f", .fails = true, .leaves = true, .answers_logins = false};
  const Scene moves{
      .name = "navigates", .asks = "Fn", .start = "F", .removed = true, .answers_logins = false};
  const Scene frame{.name = "frame",
                    .asks = "F",
                    .start = "F",
                    .leaves = true,
                    .frame_leaves = true,
                    .removed = true,
                    .crashes = true};
  const Scene script{.name = "script", .asks = "s", .leaves = true, .ends = true};
  const Scene worker{.name = "worker", .asks = "w", .start = "W", .ends = true};
  const std::string ask = "page   asks (request 1)", in = "page   frame asks (request 1)";
  const std::string send = "page   sends request 1.0", answer = "server answers request 1.0";
  return Table(
      {{"What happens to it", "Who tells the engine", "What the host is told"},
       {"It is answered and arrives", "Its session",
        Ending(page, {ask, send, answer, "server ends request 1.0"})},
       {"It is called off or breaks", "Its session",
        Ending(page, {ask, "page   calls request 1.0 off"})},
       {"The page shows another document", "`Page.frameNavigated`",
        Ending(page, {ask, "page   shows another document"})},
       {"Its frame shows another document", "`Page.frameNavigated`",
        Ending(frame, {in, "page   frame shows another document"})},
       {"Its frame is removed", "`Target.detachedFromTarget`, `Page.frameDetached`",
        Ending(frame, {in, "page   removes the frame"})},
       {"Its frame's process dies", "`Inspector.targetCrashed`",
        Ending(frame, {in, "page   the frame's process dies"})},
       {"Its frame moves to another process", "`Target.detachedFromTarget`",
        Ending(moves,
               {in, "page   frame navigates (request 2)", "page   sends request 2.0",
                "server answers request 2.0", "page   shows request 2.0 in another process"})},
       {"Its worker ends", "`Target.detachedFromTarget`",
        Ending(worker, {"page   worker asks (request 1)", "page   ends the worker"})},
       {"It is a worker's script and the worker goes first", "`Target.targetDestroyed`",
        Ending(script, {"page   starts a worker (request 1)", "page   shows another document"})}});
}
std::string Story(const char* title, const Scene& scene, const std::vector<std::string>& path) {
  std::string out = std::string("### ") + title + "\n\n```text\n";
  World world(scene);
  for (const auto& name : path) {
    auto steps = world.Steps();
    const auto step =
        std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.text == name; });
    Require(step != steps.end(), std::string(title) + ": cannot " + name);
    world.said.clear();
    step->run();
    world.Quiet();
    out += name + '\n';
    if (!world.said.empty()) out += "         -> " + world.said + '\n';
  }
  Require(world.wrong.empty(), world.wrong);
  return out + "```\n\n";
}
std::string Stories() {
  const Scene hops{.name = "hops", .asks = "f", .hops = 1, .answers_logins = false};
  const Scene routed{.name = "routed", .asks = "f", .start = "r", .hops = 1};
  const Scene moves{.name = "moves", .asks = "n", .start = "i", .answers_logins = false};
  const Scene leaves{.name = "leaves", .asks = "f", .leaves = true, .cancels = true};
  return Story(
             "Headers that come after the redirect they are about", hops,
             {"page   asks (request 1)", "told   page: request 1.0 asks",
              "page   sends request 1.0", "server redirects request 1.0",
              "page   sends request 1.1", "server answers request 1.1",
              "told   page: request 1.1 is redirected (real headers promised)",
              "told   page: request 1.1 is answered (real headers promised)",
              "told   page: request 1.0 sent headers", "told   page: request 1.0 received headers",
              "told   page: request 1.1 sent headers",
              "told   page: request 1.1 received headers"}) +
         Story("A request that is held before it is reported", routed,
               {"page   asks (request 1)", "told   page: request 1.0 is held",
                "told   page: request 1.0 asks", "host   continues 0.0"}) +
         Story("An iframe's navigation that ends in another process", moves,
               {"page   frame navigates (request 1)", "told   page: request 1.0 asks",
                "page   sends request 1.0", "server answers request 1.0",
                "page   shows request 1.0 in another process",
                "told   page: request 1.0 is answered (real headers promised)",
                "told   page: frame I F1 gets a process of its own",
                "told   F1: frame I shows a document r0", "server ends request 1.0",
                "told   F1: request 1.0 finishes", "told   page: request 1.0 sent headers",
                "told   page: request 1.0 received headers"}) +
         Story(
             "A request of a document that was replaced", leaves,
             {"page   asks (request 1)", "told   page: request 1.0 asks",
              "page   shows another document and calls off the old requests",
              "told   page: frame main shows a document main2", "told   page: request 1.0 fails"});
}

std::string Spec(const Recorded& seen, const std::vector<Checked>& results) {
  const auto n = [](auto count) { return std::to_string(count); };
  std::string text = R"(# The order of network reports

<!-- Generated by model-checking/network/network_order_test.cc. Do not edit: run it with --write. -->

Chromium reports one request from several places: the renderer or the worker that
made it, the network service, the interceptor, and the browser process, which opens
and closes the sessions. Each keeps its own order. Between them there is none. The
engine puts them together in
[`network/network_controls.h`](../../native/browser/network/network_controls.h).
Every table and example here is what that class did when the test ran it.

## Rules

1. A request is known by its own id, which is unique in the browser, whichever
   session speaks of it. Only a redirect starts a new request for the host with the
   same id.
2. Every request the host is told of ends once, with `requestfinished` or
   `requestfailed`. Chromium reports no end for a request whose document, frame,
   process, session or worker is gone, so the engine ends it when it hears of that.
   What is still reported of it later is dropped. That includes a page that is left,
   kept by Chromium and gone back to: its requests go on, but they ended for the host
   when it was left.
3. A request can be reported after the engine has heard that its document was
   replaced or its frame removed. It is ended too, unless the new document turns out
   to be its own. When another session shows the new document of a frame, the old
   session is heard to its end first: it says when the frame left it.
4. The headers really sent and received come from the network service, which says
   neither which redirect they are about nor which session's request it is. They
   belong to the first hop still waiting for some, and wait as long as the request
   is going. Those of a worker's request come on the session of the page or frame
   that owns the worker, and those still on their way when a frame changes its
   process come on the session it has next. Redirects of a worker's own script are
   not reported, only held: the script has the headers of the last one.
   The page can report the end of a service worker's script before the worker does:
   it ends when the worker, which has its body, says so.
5. A request can be held for a route before it is reported. The host is then asked
   under an id of its own, `fetch:N`, and it is not asked again when the request is
   reported. Each redirect is held once, also one that leads to the address it comes
   from. The host is never asked about a request that is over.
6. A CORS preflight is answered for the request it is made for, so it is held until
   that request is reported. When that request is over, so is the preflight.
7. Every session of a page is intercepted, since only that lets the engine answer a
   login. Without logins it is while a route is set or something is still held. The
   cache is off for exactly as long.
8. A login is answered each time the server asks for one, also when it asks again
   before Chromium has confirmed the answer before.
9. Chromium leaves some request bodies out of its report, and the engine reads them.
   The host is told of the request, and of all that comes after it, once the body is
   there. When it takes more than a second, they are told without it.
10. A command that Chromium refuses because its request or its session is gone does
   not matter, and never closes the page.

## How a request ends

)";
  text += Endings();
  text +=
      "## Examples\n\n`told` is a report that reaches the engine, and `->` is what the engine "
      "then says to the\nhost. Requests are numbered from 1 and their redirects from 0.\n\n";
  text += Stories();
  text += R"(## What is checked

After every report, in every order:

- the host is told of each request once, before anything else about it, of one response
  at most, and of one end, after which it hears nothing more;
- what it is told is true: a request said to have finished or failed did, and is said
  to be in the session that has its body;
- the headers it is shown are those of that request and that redirect;
- it is asked about each held request once, by the right id, and not after its end;
- the page is not closed.

Once every report has arrived:

- every request that is over has ended for the host, and no other has;
- every header that Chromium reported can be read, and every question of the host about
  a request that is over is answered;
- nothing is still held, and requests are intercepted and kept from the cache exactly
  where they should be;
- nothing is kept of requests that are over.

Each scene is searched breadth first up to a size, and then walked at random from its
start to its end. Most walks lean their own way: one queue is heard readily and another
late or last of all, some of what a scene can have is left out, and one walk in three
goes on from where an earlier one came upon a state no walk had been in. One walk in
four chooses evenly among what can happen next. In every scene that can have it, at every point: a request is
redirected, answered from the network or without it, asked for a login, called off, or
left; a body is read, is not there, or takes its time; a page goes back; a page or a
frame shows another document, a frame is removed, moves to another process or loses its
process; a worker ends; the host sets or removes a route, continues, aborts or fulfills;
Chromium's replies come late; the engine's timer runs; and half a minute passes.

)";
  std::vector<std::vector<std::string>> rows{
      {"Scene", "States searched", "Walks", "States walked to", "Steps", "Failures"}};
  for (const auto& scene : results)
    rows.push_back(
        {scene.name,
         scene.result.states ? n(scene.result.states) + (scene.result.all ? ", all" : "") : "none",
         scene.result.all ? "none" : n(kWalks), scene.result.all ? "none" : n(scene.result.met),
         n(scene.result.steps),
         n(scene.wrong.empty() ? 0 : 1)});
  text += Table(rows);
  text += "## What Chromium was seen to do\n\nFrom " + n(seen.recordings) +
          " recordings of real pages, " + n(seen.lines) +
          " lines, made with\n[`record.py`](record.py). The test gives each to the class "
          "again, and it has to\nsay and send the same as the engine did after every line.\n\n"
          "The recordings have " +
          n(seen.requests) + " requests, reported in " + n(seen.orders.size()) +
          " different orders. One that no\nsearch above came upon is sought: the test fails if the "
          "model of Chromium cannot show a\n"
          "request in that order, or if a rule is broken on the way.\n";
  text += R"(
## Not covered

- Requests of shared and service workers, which a class of the same kind keeps for the
  whole context. The end of a shared worker's script is passed on to its page.
- Logins that a person answers, routes from a HAR file, and response bodies. They have
  tests of their own.
- WebSockets, which `network/websocket_controls.h` keeps.
)";
  return text;
}
}  // namespace

// network_order_test RECORDINGS SPEC [--write] checks everything; --write updates the spec.
// network_order_test explore [--limit STATES] [--walks N] [--seed N] [--only SCENE] looks further:
// [--seeds N] walks with so many seeds side by side, [--seconds N] ends the walks of each then,
// and [--even] makes every walk choose evenly, as a measure for the others.
int main(int argc, char** argv) {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  Sizes sizes{.limit = kLimit, .walks = kWalks};
  std::vector<std::filesystem::path> files;
  bool write = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "explore") continue;
    if (arg == "--write")
      write = true;
    else if (arg == "--even")
      sizes.walker = 0;
    else if (!arg.starts_with("--"))
      files.push_back(arg);
    else if (i + 1 == argc)
      return 2;
    else if (arg == "--limit")
      sizes.limit = std::stoul(argv[++i]);
    else if (arg == "--walks")
      sizes.walks = std::stoul(argv[++i]);
    else if (arg == "--seed")
      sizes.seed = std::stoul(argv[++i]);
    else if (arg == "--only")
      sizes.only = argv[++i];
    else if (arg == "--seconds")
      sizes.seconds = std::stod(argv[++i]);
    else if (arg == "--seeds")
      sizes.seeds = std::stoul(argv[++i]);
    else if (arg == "--walker")
      sizes.walker = unsigned(std::stoul(argv[++i]));
    else
      return 2;
  }
  size_t bad = 0;
  const auto results = Check(sizes);
  for (const auto& scene : results) {
    std::printf("%s\n%s", scene.row.c_str(), scene.wrong.c_str());
    bad += !scene.wrong.empty();
  }
  if (bad) std::printf("%zu scenes break a rule\n", bad);
  if (files.size() == 2) {
    auto seen = ReplayAll(files[0]);
    const auto untried = Untried(seen);
    for (const auto& why : seen.wrong) std::printf("%s\n", why.c_str());
    for (const auto& order : untried) std::printf("never tried: %s\n", order.c_str());
    std::printf(
        "%zu recordings, %zu lines, %zu come out differently\n"
        "%zu requests in %zu orders, %zu never tried, %zu had to be sought\n",
        seen.recordings, seen.lines, seen.wrong.size(), seen.requests, seen.orders.size(),
        untried.size(), seen.sought);
    bad += seen.wrong.size() + untried.size() + (seen.recordings == 0);
    const auto spec = Spec(seen, results);
    if (write)
      std::ofstream(files[1], std::ios::binary) << spec;
    else if (Contents(files[1]) != spec) {
      std::printf("%s is out of date: run this test with --write\n", files[1].c_str());
      ++bad;
    }
  }
  return bad != 0;
}
