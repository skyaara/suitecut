// SPDX-License-Identifier: MIT
// The session service's state: one SuiteCut engine, the tabs every owner has
// in it, who controls each tab, one agent per owner, events and grants.
// protocol.cpp speaks protocol 0 and protocol 1 over it.
//
// A tab is controlled by nobody, an agent or a person. A person's input or
// navigation takes it; while they hold it, agent calls on it are refused with
// code `human_in_control` until they release it. An owner whose host shares
// (`tabs.share`) drives with its agent instead: its input and navigation
// leave the tab as it is, and only `tabs.take` takes it.
#pragma once
#include "suitecut/agent_driver.hpp"
#include "suitecut/browser.hpp"
#include "suitecut/code_mode.hpp"
#include "suitecut/simple_agent.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace suitecut::session {

// A refusal with the protocol's error code.
struct Refused : std::runtime_error {
  std::string code;
  Refused(std::string code, const std::string& message)
      : std::runtime_error(message), code(std::move(code)) {}
};

enum class Control { unclaimed, agent, human };
const char* control_name(Control);

// Where an owner's tabs keep cookies and site data: the engine's default
// profile, a saved profile by name (its own folder, kept across launches),
// or incognito (kept only while that owner's incognito tabs are open).
// An owner's tabs all use one, chosen by its connections' hello.
struct Storage {
  enum class Kind { standard, saved, incognito };
  Kind kind = Kind::standard;
  std::string name;  // a saved profile's, else empty
  bool operator==(const Storage&) const = default;
  // "default", "incognito" or the saved profile's name; those two words are
  // never a saved profile's name.
  std::string Wire() const;
};
// A saved profile's name: 1 to 64 of [A-Za-z0-9_-], and not "default" or
// "incognito" in any case.
bool saved_profile_name(const std::string& value);

struct Tab {
  std::string owner;
  Storage storage;  // fixed when the tab opens; a popup has its opener's
  Control control = Control::unclaimed;
  std::uint64_t generation = 1;
  std::string url = "about:blank";
  bool adopted = true;  // false until the owner's agent has a handle for a popup
  int opener = 0;       // the page that opened this popup, if any
  // What the opener asked for: {disposition, userGesture, x?, y?, width?, height?}, or null.
  Json popup;
  // A windowed page shown through a remote layer (sink "remote-layer"),
  // fixed when the tab opens; a popup has its opener's.
  bool layer = false;
  // From the engine's host events (protocol 1 only).
  bool loading = false, can_go_back = false, can_go_forward = false;
  double progress = 0;
  // The page's renderer died (the engine's pagecrash) and hasn't been
  // recovered (pagerecovered). tabs.navigate recovers it.
  bool crashed = false;
  std::uint64_t crashes = 0;  // pagecrash packets Pump has read for it
  int recovering = 0;         // recoverPage commands for it with the engine
  // tabs.stop calls on it (an engine with sleep only). A call that began
  // before one doesn't start a load after it.
  std::uint64_t stops = 0;
  // The last main-frame load's failure, {code, name, url}, until the next
  // main-frame commit or a recovery (protocol 1's host events only).
  std::optional<Json> load_error;
  // The certificate of the document the tab shows, {origin, certificate,
  // connection}, as the engine last reported it.
  Json certificate{{"origin", ""}, {"certificate", Json{}}, {"connection", Json{}}};
  // What a sleep would lose, as the engine last knew it, and whether the
  // tab's renderer was ended by tabs.sleep.
  bool audible = false, capturing = false, edited = false, sleeping = false;
  bool muted = false;  // by tabs.mute, until it says otherwise
  std::string title;   // the last title read, which a sleeping tab keeps
  // A tab with |uses| does not go to sleep, one that is |settling| (its sleep
  // is with the engine) is not used until that ends, and |peeks| at its
  // title or sound are short enough for a sleep to wait for.
  int uses = 0, peeks = 0;
  bool settling = false;
  // How long a call that reads the tab waits for it to load once it is awake.
  // A page that never finishes is read as it is then.
  std::chrono::milliseconds wake{15000};
};

// A question the page asked. JavaScript dialogs ("dialog") go to a prompt
// host, or to the agent driving the tab. A person's prompts ("file",
// "permission", "auth", "certificate", "download") go only to a host.
struct Prompt {
  std::string owner;
  int page = 0;
  std::string kind;
  std::string engine_id;  // the engine's id on that page: dialog, prompt or download
  Json info;              // what prompt.opened carries
  std::string outcome;    // set once answered through the session
  // A download given a path that a cancel is stopping: its save's own end
  // waits in |saved| for the cancel to say which came first.
  bool cancelling = false;
  Json saved;
};

// How many of an import's cookies go to the engine at once. An import has
// no size limit of its own.
inline constexpr std::size_t kImportBatch = 500;

// |maximum| 0 means any length.
bool safe_token(const std::string& value, std::size_t maximum);

struct HostOptions {
  LaunchOptions launch;
  // Tool groups agents may use. network, state and devtools are for a host to add (--tools).
  std::string tools = "core,debug,media,downloads";
  bool code = true;  // agents may run scripts over their tools
  // The recording tool's FFmpeg and ffprobe when a call names none; empty
  // keeps the driver's defaults.
  std::string ffmpeg, ffprobe;
  // The one directory an agent's files may be in (FilesRoot in agent.hpp):
  // uploads, downloads, recordings, traces and screenshots an agent names are
  // checked against it; a host's are not. suitecut-session defaults it to
  // NAME.files beside the session's socket. Empty: agents' paths are unchecked.
  std::string files_root;
  // What tabs.open, tabs.navigate and an agent's navigate tool accept.
  std::set<std::string> schemes{"http", "https"};
  // A tab's frame rate while a view shows it, unless the view asks for its
  // own: a ProMotion display's 120. Pages only paint when they change, so a
  // still page costs nothing at any rate.
  int view_fps = 120;
  // A view's scale when it asks for none: a Retina display's 2. A tab no view shows draws at
  // launch.scale, 1 in the session: the GPU process keeps a hidden offscreen page's capture
  // buffers and last frame, four times the memory at 2 (about 600 MB for eight pages).
  double view_scale = 2;
};

// What a view asks of the frames it is sent.
struct ViewOptions {
  std::optional<double> scale;  // device pixels per CSS pixel; none keeps the page's
  int fps = 0;                  // 0: the session's view_fps
  std::string format = "nv12";  // or "bgra"
  bool menus = false;           // the page's menus come as view.menu events
};
struct AttachedView {
  int pid = 0;
  double scale = 0;
  int fps = 0;
  std::string format;
};
// A remote-layer view's place: the host view's rectangle in Cocoa's global
// screen points (origin at the primary display's bottom left, y up).
struct ScreenRect {
  double x = 0, y = 0, width = 0, height = 0;
  Json Wire() const { return Json{{"x", x}, {"y", y}, {"width", width}, {"height", height}}; }
};
struct LayerView {
  int pid = 0;
  std::uint32_t context_id = 0;  // the engine's CAContext, for the host's CALayerHost
  int width = 0, height = 0;     // CSS pixels: the rectangle's size
  double scale = 0;              // the backing scale of the screen it lies on
};

// An agent call's claim on its tab, per protocol.
enum class Claim {
  after,   // protocol 0: an unclaimed tab becomes the agent's once the call has run
  before,  // protocol 1: it becomes the agent's before the call runs
};

class Host {
 public:
  explicit Host(HostOptions options);
  ~Host();
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  // False once the engine connection has died. The worker then withdraws and
  // exits, so the app's next start launches a fresh engine instead of every
  // owner getting the dead one's error.
  bool Alive() const { return !engine_lost_; }
  void Close();
  // Throws engine_exited once the engine is gone.
  void Live() const;

  std::optional<int> EnginePid() const;
  std::string EngineVersion() const;
  const std::string& ToolGroups() const { return options_.tools; }
  // The service's tool names: in its groups, less what the service keeps to itself.
  const std::set<std::string>& Tools() const { return tools_; }
  // The tool names in |groups| that this service offers.
  std::set<std::string> ToolsIn(const std::string& groups) const;
  Json Catalog(const std::set<std::string>& allowed) const;

  // Which storage |owner|'s tabs use. A hello that names one binds it; one
  // that names none leaves the owner's as it is (the default to begin with).
  // Changing it while the owner has tabs open is refused (profile_in_use):
  // a tab's storage can't change under it.
  void BindStorage(const std::string& owner, const std::optional<Storage>& requested);
  Storage StorageOf(const std::string& owner);
  // A person's import of cookies into a profile (default or saved): adds
  // them in batches and reports how many the engine took and refused. A
  // cookie the engine refuses is counted, never echoed.
  Json ImportCookies(const Storage& storage, const Json& cookies);
  // The saved profile's context, opened on first use.
  const Context& SavedContext(const std::string& profile);

  // Tabs.
  // |look|: what plays and what is typed in each tab is asked of it first.
  Json List(const std::string& owner, bool look = false);
  // |layer|: a windowed page for a remote-layer view (macOS).
  Json Open(const std::string& owner, Control control, const std::optional<std::string>& url,
            bool layer = false);
  void CloseTab(const std::string& owner, int page);
  // A person's navigation: fields are the engine command and its arguments.
  Json Navigate(const std::string& owner, int page, Json fields);
  // The certificate the tab's document was loaded with: {page, origin,
  // certificate, connection}, the last two null when there is none.
  Json Certificate(const std::string& owner, int page);
  // A person accepts the certificate the tab was just refused for: only a
  // loopback server's, which the engine checks.
  void AcceptCertificate(const std::string& owner, int page, const std::string& origin,
                         const std::string& sha256);
  // Stops the tab's load; a person's action, so it takes the tab.
  Json Stop(const std::string& owner, int page);
  // Ends a hidden tab's renderer and keeps the tab; busy while anything in it
  // would be lost. Whatever needs the page next loads it again. |rules| are
  // the engine's sleep rules, and wakeMs: how long a call that reads the tab
  // then waits for it to load.
  Json Sleep(const std::string& owner, int page, Json rules);
  Json Mute(const std::string& owner, int page, bool muted);
  Json Take(const std::string& owner, int page);
  // Whether the owner's person and agent drive its tabs together: while
  // they do, the person's input and navigation take no tab. Answers
  // {"share": bool}.
  Json Share(const std::string& owner, bool share);
  // A host connection for `owner` greeted: sharing lasts while one is open.
  void HostOpened(std::uint64_t connection, const std::string& owner);
  // Lets go of a tab held as |from|; a tab held otherwise is left as it is.
  Json Release(const std::string& owner, int page, Control from);
  Json Describe(int page);
  // A copy of the owner's tab, or unknown_page.
  Tab TabOf(const std::string& owner, int page);
  std::string CheckedUrl(const Json& value) const;

  // Views. A view is identified by its page.
  AttachedView Attach(const std::string& owner, int page, const std::string& port, bool replace,
                      bool exclusive, const ViewOptions& view = {});
  void Detach(const std::string& owner, int page);
  // The display the host shows the tab's view on: the engine's screen command's fields, or none
  // to let the view be its own screen again.
  void SetScreen(const std::string& owner, int page, Json fields);
  // Remote-layer views, on a layer tab: the engine's context id to host,
  // the view's place as the host's window moves, and whether it is shown.
  // Detach revokes the id.
  LayerView AttachLayer(const std::string& owner, int page, const ScreenRect& rect, bool visible,
                        bool replace, bool menus);
  LayerView PlaceLayer(const std::string& owner, int page, const ScreenRect& rect);
  void ShowLayer(const std::string& owner, int page, bool visible);
  // Whether the engine can make layer pages (its ready says layerViews).
  bool LayerViews() const { return layer_views_; }
  Json Screenshot(const std::string& owner, int page);
  // Returns the page's scale after the resize.
  double Resize(const std::string& owner, int page, int width, int height,
                std::optional<double> scale = std::nullopt);
  // Sends a viewer's input command; |takes| makes the tab the person's first.
  void Input(const std::string& owner, int page, Json fields, bool takes);
  // The same without waiting: the engine's answer comes later, for Settle.
  suitecut::Request SubmitInput(const std::string& owner, int page, Json fields, bool takes);
  // Waits for a submitted command; throws what the engine refused.
  static void Settle(suitecut::Request& request);
  // A view's own engine command (zoom, find, menus): its reply.
  Json ViewCommand(const std::string& owner, int page, Json fields);
  // Queues an event for the owner's readers.
  void Notify(const std::string& owner, Json event);

  // Agent calls run one at a time per owner; different owners' calls do not
  // wait for each other. |expected| is protocol 1's expectGeneration.
  struct CallResult {
    Json result;
    std::uint64_t generation = 0;
    bool control_lost = false;
  };
  // `allowed` is what a script run by the code tool may call: the caller's
  // own tools. Without it, every tool of the session. `confined` (an agent's
  // call) checks every file the call names against the files root, and a path
  // it refuses is path_refused before anything reaches the engine; a host's
  // call names files anywhere.
  CallResult Agent(const std::string& owner, int page, const std::string& tool,
                   const Json& arguments, Claim claim, std::optional<std::uint64_t> expected,
                   const std::set<std::string>* allowed = nullptr, bool confined = false);
  // Where agents' files go, or null if the session checks none.
  const FilesRoot* Files() const { return files_root_.get(); }
  bool Code() const { return tools_.contains("code"); }

  // Protocol 0's long-poll: the session-wide change counter.
  Json Watch(const std::string& owner, std::uint64_t cursor, std::chrono::milliseconds timeout);

  // Protocol 1's events, per owner. A reader is a connection; its events are
  // kept until every reader of that owner has seen them, and dropped while
  // an owner has no reader (the next one gets `resync`).
  Json NextEvents(std::uint64_t reader, const std::string& owner, std::uint64_t cursor,
                  std::chrono::milliseconds timeout);
  void ReaderGone(std::uint64_t reader);

  // Whether the engine sends host events (loading, titles, cursors, IME).
  bool HostEvents() const { return host_events_; }
  // Whether failed main-frame loads reach tabs as loadError.
  bool LoadErrors() const { return load_errors_; }
  // Whether the engine reports pages' certificates and accepts loopback ones.
  bool Certificates() const { return certificates_; }
  // Whether the engine can put a tab to sleep, and says what plays in it.
  bool Sleeps() const { return sleeps_; }
  bool Mutes() const { return mutes_; }
  // Whether the engine takes the display a view is on.
  bool Screens() const { return screens_; }

  // Prompts. While an owner has a connection that said it shows prompts,
  // that owner's pages hold their dialogs for an answer (the engine's 30 s
  // deadline still applies); with none, dialogs get their default answers,
  // as before. |host| is false for an agent, which may answer only a dialog
  // on a tab it holds.
  //
  // With host events, while the owner has a host connection (|person|) that
  // shows prompts, a person's prompts are held too, with no deadline of the
  // session's: file choosers, permission requests, HTTP authentication,
  // client certificates, and where to save a download on a tab the agent does
  // not hold. When the last such host leaves, the default policy answers them.
  void PromptHost(std::uint64_t connection, const std::string& owner, bool person);
  Json AnswerPrompt(const std::string& owner, bool host, const std::string& prompt,
                    const Json& answer);

  // Grants: one owner, chosen tool groups, an optional lifetime.
  struct Grant {
    std::string owner;
    std::string groups;
    std::optional<std::chrono::steady_clock::time_point> expires;
  };
  std::string AddGrant(Grant grant);
  bool Revoke(const std::string& owner, const std::string& token);
  std::optional<Grant> GrantFor(const std::string& token);

 private:
  // Keeps a tab awake while it is held: waits out a sleep under way, and
  // wakes a tab that sleeps as |wake| says. Made and dropped outside state_.
  enum class Wake {
    none,       // what comes next loads another page anyway
    committed,  // enough to show or feed the page while it loads
    loaded,     // for a call that reads the page: a loading one looks empty
  };
  class Use {
   public:
    Use(Host& host, int page, Wake wake = Wake::committed);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
    // The tab's stops as this use began.
    std::uint64_t stops() const { return stops_; }

   private:
    void Release();
    Host& host_;
    const int page_;
    std::uint64_t stops_ = 0;
  };
  // A short look at a tab, which |awake| says it can take; a sleep waits for it.
  struct Peek {
    Peek(Host& host, int page);
    ~Peek();
    Peek(const Peek&) = delete;
    Peek& operator=(const Peek&) = delete;
    Host& host;
    const int page;
    bool awake = false;
  };
  struct OwnerAgent {
    std::mutex mutex;
    std::unique_ptr<AgentDriver> driver;
    std::unique_ptr<SimpleAgent> simple;
    std::unique_ptr<CodeRunner> code;  // its script page opens with the first script
    // The tabs the running call switched to, awake until it ends.
    std::vector<std::unique_ptr<Use>> switched;
  };
  struct Events {
    // Cursors start at 1, so a cursor of 0 always means a first read.
    std::uint64_t sequence = 1;  // the last event's number
    std::uint64_t floor = 1;     // cursors below this have missed events
    std::deque<std::pair<std::uint64_t, Json>> kept;
    std::map<std::uint64_t, std::uint64_t> readers;  // reader -> the cursor it last asked from
  };

  OwnerAgent& AgentOf(const std::string& owner);
  Json Run(OwnerAgent& agent, const std::string& name, const Json& arguments);
  // A tabs step of |owner|'s act sequence, with the owner's call lock held:
  // what it may do here in place of the pages tool agents don't have.
  Json StepTabs(const std::string& owner, OwnerAgent& agent, const Json& request, bool check_only);
  // Runs one agent call (a tool, or a script of them) on |page|.
  void AgentCall(OwnerAgent& agent, int page, const std::string& tool, const Json& arguments,
                 Claim claim, std::uint64_t held, std::uint64_t stops,
                 const std::set<std::string>* allowed, CallResult& out);
  // For an agent's navigate or history call that can recover a crashed tab:
  // the recovery's target and load state.
  std::optional<std::pair<Json, std::string>> AgentRecovery(const std::string& tool,
                                                            const Json& arguments) const;
  std::string Title(int page);
  void NavigateEngine(int page, Json fields);
  // Restarts a crashed or sleeping tab's renderer: |fields| names the recovery's target
  // (url, or history back or forward; none reloads the page that crashed),
  // and |wait| its load state. Returns the engine's answer once the tab is
  // live, or none when another navigation had recovered it already (the
  // caller's own command still has to run); Refused navigation_failed if it
  // can't be recovered, or was stopped since the caller's use, which began at
  // |stops|.
  std::optional<Json> RecoverEngine(int page, Json fields, const std::string& wait,
                                    std::uint64_t stops);
  // With state_ held: throws if the tab was stopped since |stops|.
  void RefuseStoppedLocked(int page, std::uint64_t stops) const;
  bool Crashed(int page) const;
  // Whether the tab has no renderer: it crashed or sleeps.
  bool Dead(int page) const;
  // With state_ held: the tab's renderer was ended by a sleep.
  void SleptLocked(int page, Tab& tab);
  // With state_ held: what the engine says plays and is typed in the tab.
  bool ActivityLocked(Tab& tab, const Json& activity);
  // Asks the owner's live tabs for it, all at once.
  void LookAtTabs(const std::vector<int>& pages);
  std::uint64_t CrashesSeen(int page) const;
  // Marks the tab crashed, from the engine's refusal before its packet:
  // only while Pump has read no crash since |seen|.
  void MarkCrashed(int page, std::uint64_t seen);
  // With state_ held: marks |tab| crashed and ends its load.
  void CrashedLocked(int page, Tab& tab);
  // Throws an engine refusal: page_crashed for a crashed page's.
  [[noreturn]] static void EngineRefused(const Json& header);
  void TakeLocked(int page, Tab& tab);
  // With state_ held: what a person's input or navigation does to |tab|. It
  // takes it, unless |owner| shares.
  void TakeByPersonLocked(const std::string& owner, int page, Tab& tab);
  // Sends a viewport command and keeps the scale the engine says it applied.
  double Rescale(int page, Json fields);
  double ScaleOf(int page) const;
  Json Engine(int page, Json fields,
              std::chrono::milliseconds timeout = std::chrono::milliseconds(10000));
  // Its two halves. Submit only queues the command, so state_ may be held;
  // Answer waits for the engine, so it may not.
  suitecut::Request Submit(int page, Json fields,
                           std::chrono::milliseconds timeout = std::chrono::milliseconds(10000));
  static Json Answer(suitecut::Request& request);
  Tab& Owned(const std::string& owner, int page);
  Json TabJson(int page, const Tab& tab, const std::string& title) const;
  // Outside state_: turns holding on or off for |pages|. -1 leaves it.
  void Hold(const std::vector<int>& pages, int dialogs, int person);
  // With state_ held: the page's prompts are gone, with |outcome|. |kinds|
  // is "dialog", "person" or empty for both.
  void DropPrompts(int page, const std::string& outcome, const std::string& kinds = "");
  // With state_ held: whether |owner| has a host that shows a person's prompts.
  bool PersonHost(const std::string& owner) const;
  // With state_ held. A held request the session answers by the default policy
  // at once, outside state_, is returned as its engine prompt id.
  std::optional<std::string> HostPacket(int page, const Json& event);
  void DialogPacket(int page, const Json& dialog);
  void DownloadPacket(int page, const Json& download);
  Json AnswerPerson(const std::string& prompt, Prompt held, const Json& answer);
  Json CancelSaving(const std::string& prompt, const Prompt& held);
  void SaveDownload(const std::string& prompt, int page, std::string download, std::string path);
  // With state_ held: the change counter, and an event for |owner|.
  void Changed();
  void Emit(const std::string& owner, Json event);
  void EmitTab(int page, const Tab& tab);
  // With the owner's call lock held: its driver drops the pages the engine
  // closed and takes a handle for each new popup.
  void SyncPages(const std::string& owner, OwnerAgent& agent);
  void Pump();

  HostOptions options_;
  std::unique_ptr<Browser> browser_;
  std::shared_ptr<const FilesRoot> files_root_;
  std::shared_ptr<Transport> transport_;
  std::set<std::string> tools_;
  Json catalog_ = Json::array{};

  std::mutex owners_mutex_;
  std::map<std::string, std::unique_ptr<OwnerAgent>> owners_;

  // Imports run one at a time.
  std::mutex import_mutex_;
  // One context per saved profile, for every owner's tabs and for imports:
  // the engine refuses a second while one is open. Kept while the engine
  // lives.
  std::mutex saved_mutex_;
  std::map<std::string, Context> saved_contexts_;

  mutable std::mutex state_;
  std::condition_variable changed_;
  std::map<int, Tab> tabs_;
  std::map<std::string, Storage> storage_;  // owner -> its tabs' storage, once bound
  // Owners with a tab being opened: it counts as open for BindStorage, so
  // the owner's profile can't change between choosing it and the tab.
  std::map<std::string, int> opening_;
  std::set<std::string> sharing_;  // owners whose person and agent drive together
  // owner -> its open host connections; sharing ends with the last of them
  std::map<std::string, std::set<std::uint64_t>> hosts_;
  std::set<int> views_;                 // pages with an attached view, for view_busy
  std::set<int> screened_;              // pages with a host's display
  std::set<int> layer_views_attached_;  // of those, remote-layer views
  // Each page's scale, once a resize or view set it; the launch scale before.
  std::map<int, double> scales_;
  std::uint64_t version_ = 1;
  std::map<std::string, Events> events_;
  std::map<std::string, Grant> grants_;
  // Pages the engine closed that an owner's driver still holds, until
  // SyncPages drops them.
  std::map<std::string, std::vector<int>> gone_;
  bool host_events_ = false;
  bool layer_views_ = false;
  // The engine's ready says it sends loaderror, and aims a recovery.
  bool load_errors_ = false, recover_target_ = false;
  bool screens_ = false;       // the engine's ready says hostScreen
  bool certificates_ = false;  // the engine's ready says certificates
  bool sleeps_ = false;        // the engine's ready says sleep
  bool mutes_ = false;         // the engine's ready says mute
  std::map<std::string, Prompt> prompts_;
  std::map<std::string, std::set<std::uint64_t>>
      prompt_hosts_;  // owner -> connections that show prompts
  std::map<std::string, std::set<std::uint64_t>>
      person_hosts_;  // owner -> such connections that are hosts
  std::uint64_t download_prompts_ = 0;
  std::mutex savers_mutex_;
  std::vector<std::thread> savers_;  // downloads being saved where a person chose

  std::atomic<bool> stopping_{false}, closed_{false}, engine_lost_{false};
  std::thread pump_;
};

}  // namespace suitecut::session
