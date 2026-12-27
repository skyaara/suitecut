// SPDX-License-Identifier: MIT
#pragma once
#include <map>
#include <mutex>

#include "app/context_menus.h"
#if defined(__APPLE__)
#include "app/layer_window.h"
#include "media/audio_monitor.h"
#endif
#include "dom/closed_shadow_roots.h"
#include "input/person_prompts.h"
#include "context/page_activity.h"
#include "page/frame_ownership.h"
#include "page/window_mode.h"
#include "runtime/engine.h"
namespace suitecut::browser {
// True when the engine was launched with --suitecut-host-events=1 (page/host_events.cc).
bool HostEventsEnabled();
// A page's origin, "" for one without a network origin: about:blank, data:, file:
// (page/certificates.cc).
std::string OriginOf(const CefString& url);

class Source : public CefClient,
               public CefLifeSpanHandler,
               public CefRenderHandler,
               public CefAudioHandler,
               public CefLoadHandler,
               public CefRequestHandler,
               public CefDevToolsMessageObserver,
               public CefJSDialogHandler,
               public CefDownloadHandler,
               public CefContextMenuHandler,
               public CefDisplayHandler,
               public CefPermissionHandler,
               public CefDialogHandler,
               public CefFindHandler,
               public CefFrameHandler {
  // Declared first so every other Source member is destroyed before its real
  // object lifetime is retired; constructor unwinding is balanced as well.
  suitecut::NativeSourceLifetimeReceipt native_source_lifetime_;

 public:
  Source(Writer& writer, Engine& engine, int page, int width, int height, double scale, bool i420);
  friend class Engine;
  // The thread that reads commands from stdin, and the pipe StopReader wakes it through.
  void StartReader();
  void StopReader();
  void SendPacket(Dict header, std::vector<uint8_t> data = {});
  void Error(const char* message);
  // Queues the error packet alone. It reads no page state, so a thread that
  // cannot reach the UI thread may call it.
  void ErrorPacket(const char* message);
  // Counts a bookkeeping anomaly that Chromium itself survives (a reply that
  // never came, an event out of order, a full table) without closing the page.
  void Degraded(const std::string& message) { ++degraded_[message]; }
  CefRefPtr<CefFrameHandler> GetFrameHandler() override;
  void OnFrameCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame) override;
  void OnFrameDestroyed(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame) override;
  void OnFrameDetached(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame) override;
  bool OnProcessMessageReceived(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame,
                                CefProcessId sender, CefRefPtr<CefProcessMessage> message) override;
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override;
  CefRefPtr<CefDialogHandler> GetDialogHandler() override;
  bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode mode, const CefString&, const CefString&,
                    const std::vector<CefString>&, const std::vector<CefString>&,
                    const std::vector<CefString>&,
                    CefRefPtr<CefFileDialogCallback> callback) override;
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString& origin,
                              uint32_t requested,
                              CefRefPtr<CefPermissionPromptCallback> callback) override;
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                      const CefString& origin, uint32_t requested,
                                      CefRefPtr<CefMediaAccessCallback> callback) override;
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override;
  bool DoClose(CefRefPtr<CefBrowser> browser) override;
  CefRefPtr<CefRenderHandler> GetRenderHandler() override;
  CefRefPtr<CefAudioHandler> GetAudioHandler() override;
  CefRefPtr<CefLoadHandler> GetLoadHandler() override;
  CefRefPtr<CefRequestHandler> GetRequestHandler() override;
  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override;
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override;
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override;
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override;
  CefRefPtr<CefCommandHandler> GetCommandHandler() override {
    static CefRefPtr<CefCommandHandler> commands =
        ChromeWindowMode() ? new ChromeWindowCommands : nullptr;
    return commands;
  }
  void OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame,
                       const CefString& address) override;
  bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&) override;
  bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                        const CefString& name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override;
  void OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                         CefRefPtr<CefDownloadItemCallback> callback) override;
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser> browser,
                                                                 CefRefPtr<CefFrame> frame,
                                                                 CefRefPtr<CefRequest> request,
                                                                 bool navigation, bool download,
                                                                 const CefString&, bool&) override;
  bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString& origin, JSDialogType type,
                  const CefString& message, const CefString& default_value,
                  CefRefPtr<CefJSDialogCallback> callback, bool& suppress) override;
  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString& message, bool,
                            CefRefPtr<CefJSDialogCallback> callback) override;
  void OnResetDialogState(CefRefPtr<CefBrowser>) override;
  void OnDialogClosed(CefRefPtr<CefBrowser>) override;
  void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                           CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel> model) override;
  void OnContextMenuDismissed(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>) override;
  void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override;
  bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) override;
  bool GetScreenPoint(CefRefPtr<CefBrowser>, int view_x, int view_y, int& screen_x,
                      int& screen_y) override;
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
  void NativeStartContextHeaders();
  void NativeStartContextHAR();
#include "controllers/network/context_route_source.inc"
  bool ContextWorkerNetworkEvent(Dict event);
  void NativeStartPrivateResponseSession();
  static bool NativePrivateBodyFallback(bool actual_ok, const std::string& actual_json);
  void NativeImageStreamEvent(const std::string& method, Dict actual, const std::string& session);
  void NativeReadResponseBody(const std::string& session, const std::string& request,
                              double deadline, suitecut::NativeResponseBodyReads::Reply reply);
  void NativeReadRequestBody(const std::string& session, const std::string& request,
                             double deadline, suitecut::NativeRequestBodyReads::Reply reply,
                             suitecut::NativeRequestBodyReads::Receipt receipt);
  void OnBeforeClose(CefRefPtr<CefBrowser> actual_browser) override;
  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int popup_id,
                     const CefString& target_url, const CefString&,
                     CefLifeSpanHandler::WindowOpenDisposition, bool, const CefPopupFeatures&,
                     CefWindowInfo& window, CefRefPtr<CefClient>& client, CefBrowserSettings&,
                     CefRefPtr<CefDictionaryValue>& extra_info, bool*) override;
  void OnBeforePopupAborted(CefRefPtr<CefBrowser>, int popup_id) override;
  [[gnu::noinline]] void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type,
                                 const RectList& dirty, const void* buffer, int width,
                                 int height) override;
#if defined(__APPLE__)
  void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                          const RectList& dirty, const CefAcceleratedPaintInfo& info) override;
#endif
  void OnPopupShow(CefRefPtr<CefBrowser>, bool show) override;
  void OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect) override;
  bool GetAudioParameters(CefRefPtr<CefBrowser>, CefAudioParameters& params) override;
  void OnAudioStreamStarted(CefRefPtr<CefBrowser>, const CefAudioParameters& params,
                            int channels) override;
  void OnAudioStreamPacket(CefRefPtr<CefBrowser>, const float** data, int frames,
                           int64_t pts) override;
  void OnAudioStreamStopped(CefRefPtr<CefBrowser>) override;
  void OnAudioStreamError(CefRefPtr<CefBrowser>, const CefString&) override;
  // Reports an audio failure from whichever thread CEF raised it on.
  void AudioFailed(std::string message);
  void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status) override;
  void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code,
                   const CefString&, const CefString&) override;
  void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title) override;
  void OnFaviconURLChange(CefRefPtr<CefBrowser>, const std::vector<CefString>& urls) override;
  // Host events (page/host_events.cc), sent only with --suitecut-host-events=1.
  void OnLoadingStateChange(CefRefPtr<CefBrowser>, bool loading, bool back, bool forward) override;
  void OnLoadingProgressChange(CefRefPtr<CefBrowser>, double progress) override;
  bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle cursor, cef_cursor_type_t type,
                      const CefCursorInfo& custom) override;
  void OnImeCompositionRangeChanged(CefRefPtr<CefBrowser>, const CefRange& range,
                                    const RectList& bounds) override;
  void HostEvent(const char* name, Dict fields);
  void HostCommand(int id, Dict message);
  // The page's certificate, and accepting a loopback server's refused one
  // (page/certificates.cc), host events only.
  void ReportCertificate();
  void SendCertificate(const std::string& origin, Dict certificate, Dict connection);
  void DescribeRefusedCertificate(ErrorCode code, const std::string& url, Dict fields);
  void RecheckLocalCertificate(const CefString& url);
  void AcceptCertificate(int id, Dict message);
  // The last one refused for this page's own document.
  struct RefusedCertificate {
    std::string url, host, origin, sha256;
    bool local = false;
    Dict certificate;
  } refused_certificate_;
  std::string certificate_sent_;
  // The main frame's last load failed: it shows an error page, not a document.
  bool load_failed_ = false;
  void VisitCurrentEntry(std::function<void(CefRefPtr<CefNavigationEntry>)> visit);
  // Whether a hidden page may lose its renderer, and ending it
  // (page/sleep.cc), host events only.
  void OnMediaAccessChange(CefRefPtr<CefBrowser>, bool video, bool audio) override;
  void NoteInput(const std::string& method, const Dict& params);
  void NoteWritten();
  void NoteRequest(const std::string& method, const Dict& data, const std::string& session);
  void TellActivity();
  struct Look;
  void ActivityCommand(int id);
  void SleepCommand(int id, const Dict& message);
  void LookAtFrame(int id, std::shared_ptr<Look> look);
  void LookAtObjects(int id, std::shared_ptr<Look> look, int context, const std::string& session,
                     std::size_t kind = 0);
  void LookAtTargets(int id, std::shared_ptr<Look> look);
  std::string SleepRefusal(int id, const suitecut::PageActivity::State& state) const;
  void StayAwake(int id, const std::string& reason);
  // The renderer is asked whether it may end, the page told that it goes, and
  // the renderer then ended; a page that could not go is told that it stays.
  void AskRenderer(int id, const std::shared_ptr<Look>& look);
  bool SendSleep(bool now);
  void CallSleepOff(const std::string& reason);
  bool InFrames(std::string frame, const std::set<std::string>& outer) const;
  int TellFrames(const char* script, bool all, std::function<void(Dict)> done);
  void AskPage();
  void LeavePage();
  void LeftPage();
  void ReturnToPage();
  // The renderer went: whether because it was asked to.
  bool EndedForSleep() const;
  void RendererSlept(const char* reason);
  bool SleepMessage(CefProcessId sender, const CefRefPtr<CefProcessMessage>& message);
  suitecut::PageActivity activity_;
  suitecut::SleepRules sleep_rules_;  // the last sleep command's
  bool SleepRulesFrom(const Dict& message);
  // What the document that wakes a page that slept is given back, if it is
  // still the same page: |loader|, once it is there.
  struct Left {
    double x = 0, y = 0;     // where the page was scrolled to
    std::string url, state;  // |state| is history.state as JSON, or ""
    std::string loader;
  };
  struct Sleeping {
    int operation = 0;  // the sleep command waiting for the renderer to go
    int leaving = 0;    // frames whose pagehide handlers have not finished
    double until = 0;   // the renderer's end before this is a sleep's
    std::string title;
    Left left;
    std::set<std::string> pdfs;
  } sleeping_;
  bool told_to_leave_ = false;  // its pagehide handlers ran, or may have
  std::optional<Left> left_;
  std::string note_;  // Chromium's name for the script that gives it back, or ""
  void LeaveNote();
  void ForgetNote();
  void WokenDocument(const std::string& url, const std::string& loader);
  void RestoreScroll();
  // Find in page and native menus for a window (page/host_menus.cc), host
  // events only.
  CefRefPtr<CefFindHandler> GetFindHandler() override { return this; }
  void OnFindResult(CefRefPtr<CefBrowser>, int identifier, int count, const CefRect& selection,
                    int active, bool final_update) override;
  bool RunContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>,
                      CefRefPtr<CefMenuModel>, CefRefPtr<CefRunContextMenuCallback>) override;
  bool HostMenus() const;
  void FindCommand(int id, Dict message);
  void MenuCommand(int id, Dict message);
  void SelectPopupOpened();
  // A layer page's <select> is about to run its native menu while the host
  // takes menus: read the select and send it as a menu, and tell |show|
  // false; true for a select the engine can't read (in a cross-origin frame),
  // whose native menu then runs.
  void LayerSelectMenu(std::function<void(bool show)> show);
  void CloseMenu(const char* reason);
  // While a host takes menus: the open one (0 for none), how it answers, and
  // whether the page's <select> popup stays out of frames while it is read.
  bool host_menus_ = false, popup_held_ = false;
  int menu_sequence_ = 0, open_menu_ = 0, select_options_ = 0;
  CefRefPtr<CefRunContextMenuCallback> menu_callback_;
  std::string find_text_;
  bool find_case_ = false;
  // CEF numbers each find request; results below the current search's are
  // a stopped search's and are dropped.
  int find_floor_ = 0, find_last_ = -1;
  // The wheel's sub-pixel scroll not yet sent: CEF takes whole pixels.
  double wheel_rest_x_ = 0, wheel_rest_y_ = 0;
  // Prompts that go to the person (page/person_prompts.cc), host events only.
  void PersonPromptsCreate();
  bool PersonPromptsOn() const;
  bool FilePrompt(cef_file_dialog_mode_t mode, const CefString& title,
                  const CefString& default_path, const std::vector<CefString>& filters,
                  CefRefPtr<CefFileDialogCallback> callback);
  bool PermissionPrompt(uint64_t prompt_id, const CefString& origin, uint32_t requested,
                        CefRefPtr<CefPermissionPromptCallback> callback);
  bool MediaPrompt(const CefString& origin, uint32_t requested,
                   CefRefPtr<CefMediaAccessCallback> callback);
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t prompt_id,
                                 cef_permission_request_result_t result) override;
  bool OnSelectClientCertificate(CefRefPtr<CefBrowser>, bool proxy, const CefString& host, int port,
                                 const X509CertificateList& certificates,
                                 CefRefPtr<CefSelectClientCertificateCallback> callback) override;
  void AuthPrompt(CefRefPtr<CefBrowser> browser, Dict info, bool agent_credentials,
                  CefRefPtr<CefAuthCallback> callback, std::function<void()> policy);
  // A Fetch.authRequired challenge that a person answers: |today| is what
  // today's policy would send, |answer| sends a Fetch decision.
  void FetchAuthPrompt(Dict input, Dict today, std::function<void(Dict)> answer);
  void PersonPromptCommand(int id, const std::string& action, Dict message);
  void OnLoadStart(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, TransitionType) override;
  void OnRenderViewReady(CefRefPtr<CefBrowser>) override;
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus, int,
                                 const CefString&) override;
  bool OnDevToolsMessage(CefRefPtr<CefBrowser>, const void* message, size_t size) override;
  void ToolResult(int id, bool success, const void* result, size_t size,
                  const std::string& session);
  std::set<std::string> init_snapshot_requests_;
  struct ChildBootstrap {
    std::string frame;
    bool ignored = false;
    int phase = 0, remaining = 0;
    double deadline = 0;
    bool late = false;
  };
  std::map<std::string, ChildBootstrap> pending_child_bootstraps_;
  bool child_bootstrap_task_ = false, child_bootstrap_timer_ = false,
       child_bootstrap_failed_ = false;
  void FailChildBootstrap(const std::string& error);
  void WakeChildBootstrapDeadlines();
  void ChildBootstrapFinished(const std::string& session, const std::string& frame, bool ok,
                              const std::string& error);
  void DeferChildBootstrap(const std::string& session, const std::string& frame, bool ignored);
  void WakeChildBootstraps();
  std::deque<std::pair<Dict, std::string>> init_snapshot_continuations_;
  size_t init_snapshot_continuation_count_ = 0;
  bool init_snapshot_continuation_task_ = false;
  void WakeInitSnapshotContinuations();
  bool InitSnapshotTraffic(const std::string& method, Dict data, const std::string& session);
  // Whether ToolEvent acts on this method. Callers check first so an event it
  // would drop costs nothing, then pass params it may keep (an owned copy).
  static bool ToolEventWanted(const std::string& method);
  void ToolEvent(const std::string& method, Dict data, const std::string& session);

 private:
  using DevToolsCallback = std::function<void(bool, const std::string&)>;
  struct DevToolsCall {
    int owner;
    DevToolsCallback callback;
    std::string session;
    bool retain_after_cancel = false;
    bool retained_control = false;
    bool lossless_scalars = false;
    uint64_t artifact_generation = 0;
    bool artifact_capture = false;
    bool selector_group_release = false;
  };
  struct NetworkCall {
    std::string session;
    suitecut::NetworkControls::Result callback;
    double deadline;
    bool expired = false;
  };
  struct UtilityWorld {
    std::string frame, session, loader;
  };
  struct ObjectHandle {
    std::string object_id, group, frame_id;
    int context = 0;
    std::string session, node_id, context_identity;
    uint64_t renderer_epoch = 0;
  };
  // ownership_ decides whose the frame is and which contexts it has.
  struct FrameState : suitecut::FrameOwner {
    std::string name, url, loader;
    uint64_t context_generation = 0;
    std::set<std::string> milestones;
    uint64_t navigation = 0;
    double network_activity = 0;
  };
  void FrameContextChanged(FrameState& frame);
  void FrameContextCreated(Dict data, const std::string& session);
  void MainContextInUse(FrameState& frame);
  struct Navigation {
    std::string frame, url, wait, loader, previous_loader, api;
    std::string wanted_url;  // waitForURL: the address the frame must have as well
    int timeout = 30000;
    uint64_t after = 0, history_candidate = 0, native_download_after = 0;
    std::string download_abort, download_abort_url;
    bool download_created = false;
    int history_entry = -1;
    std::string history_url;
    bool history_pending = false, history_verified = false;
    bool dispatched = false, same_document = false, wait_only = false, next = false,
         replace_initial = false, recovery = false;
  };
  struct Document {
    std::string frame, request, session, loader, method, url;
    Dict response;
    bool finished = false;
    std::string error;
    bool document = false;
  };
  struct ActiveRequest {
    std::string frame;
    double started;
    // The document that made the request; empty when DevTools names none.
    std::string loader;
    std::string request;  // "METHOD url"
    // A frame's own document request. The browser process ends one that never commits; one
    // whose document committed ends with that document (FrameDocument).
    bool navigation = false;
  };
#include "controllers/dom/element_state_controller.inc"
#include "controllers/dom/selector_wait_controller.inc"
#include "controllers/dom/frame_element_controller.inc"
#include "controllers/dom/owner_frame_controller.inc"
#include "controllers/dom/query_selection_controller.inc"
#include "controllers/dom/handle_disposal_controller.inc"
#include "controllers/lifecycle/page_error_controller.inc"
#include "controllers/lifecycle/console_controller.inc"
  Dict FrameJson(const FrameState& frame);
  struct EventRecord {
    uint64_t sequence;
    std::string event, json;
  };
  void JournalEvent(uint64_t sequence, const std::string& event, const std::string& json);
  void FrameEvent(const char* event, const FrameState& frame);
  // False if the report is about a document the frame no longer has.
  bool StoreFrame(Dict info, const char* event, const std::string& session = "",
                  bool restored = false);
  void ImportFrameTree(Dict tree, const std::string& session = "");
  void MaybeReady();
  bool PopupDocumentCommitted() const;
  // for_good: it was removed from its page. Otherwise its page is gone, which can come back.
  void DetachFrame(const std::string& root, bool for_good = false);
  void RequestFrameTree(const std::string& session);
  // For SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS: which session speaks for each frame, and with which
  // contexts. model-checking/frames/frame_ownership_test.cc has to come to the same from the same
  // events.
  void LogFrameOwners() const;
  // A frame now shows the document `loader`: its load milestones start over and the requests
  // its previous document left unanswered end. Nothing changes when it already showed it.
  void FrameDocument(FrameState& frame, const std::string& loader, const std::string& session);
  // Ends a request that Chromium will report no end for: it stops counting as network
  // activity and a body read of it fails with `reason`.
  void RequestEndedWithoutEvent(const std::string& request, const std::string& session,
                                const std::string& reason);
  void SharedWorkerScriptEnded(const std::string& method, Dict params);
  void InvalidateFrameHandles(const std::string& frame);
  std::string FrameId(Dict message);
  void EnsureUtilityWorld(const std::string& id);
  // A frame's DOM world costs its renderer about 0.4 MB, so a page has
  // none until a command that can use one arrives (page/frames.cc).
  void WantDomWorlds();
  bool DeferForDomWorlds(int id, std::function<void()> run);
  void DomWorldsSettled(bool expired);
  void WithFrame(int owner, const std::string& frame, std::function<void(int)> action,
                 bool utility = false);
  struct ArgumentWork {
    int owner, context;
    std::uint64_t generation;
    size_t index = 0;
    std::vector<ObjectHandle> handles;
    Dict params;
    CefRefPtr<CefListValue> arguments;
    std::function<void()> done;
  };
  void ArgumentStep(std::shared_ptr<ArgumentWork> work);
  std::string HandleGuid(int id);
  std::string MissingHandle(int id);
  void HandleArguments(int id, Dict message, Dict params, bool destination_receiver,
                       std::function<void()> done);
  void Handle(int id, Dict message, bool frame_ready = false);
#include "controllers/input/input_work.inc"
  double Number(Dict message, const char* key);
  Dict KeyPacket(const std::string& name, bool down);
#include "controllers/input/input_retirement.inc"
#include "controllers/input/input_queue.inc"
  Dict MousePacket(const std::string& type, const std::string& button, int count);
  // A host's pointer or wheel event may name the modifier keys held down
  // ("modifiers", DevTools' bits): they are used for it, and a modifier key
  // still held here that the host says is up (its key-up was lost) is let go.
  void HostPointerModifiers(Dict message);
  void DispatchCefMouse(Dict params);
  void InputCall(std::shared_ptr<InputWork> work, const std::string& method, Dict params,
                 std::function<void()> done);
  void ContinueInput(std::shared_ptr<InputWork> work, int delay = 0);
  void PumpInput();
  void InputStep(std::shared_ptr<InputWork> work);
#include "controllers/input/input_admission.inc"
  void SetupLocatorModifiers(int id, Dict message);
  void RestoreLocatorModifiers(int id);
  void CompleteVisibilityEmpty(int id, uint64_t generation = 0);
  void CompleteVisibilityInFrame(const std::string& frame);
  void CompleteVisibilityInContext(const std::string& session, int context = 0,
                                   const std::string& identity = "");
  bool VisibilityScopeGone(int id) const;
  void CompleteCountZero(int id);
  void CompleteCountsInFrame(const std::string& frame);
  void CompleteCountsInContext(const std::string& session, int context = 0,
                               const std::string& identity = "");
  void Complete(int id, bool ok, const std::string& error = "", const std::string& json = "");
  // A locator timeout with its call log, as Playwright reports it.
  std::string LocatorTimeout(int id);
  // Ends a command that an open dialog keeps from being answered, and all of them as one opens.
  void DialogStopped(int id);
  void DialogOpened();
  void WakeDeadlines();
  // Posts the one deadline timer: 10 ms while work is pending, or a long
  // passive interval while only network retention records wait to expire.
  void ScheduleDeadlines(bool passive);
  void Deadlines();
  int AllocateDevToolsId();
  bool SubmitDevTools(int id, const std::string& method, Dict params, const std::string& session);
  void MarkFinalReleaseSubmitted(int command);
  int SendDevTools(const std::string& method, Dict params, const std::string& session = "");
  void EnableSession(const std::string& session);
  void AutoAttach(const std::string& session);
  void DevTools(int owner, const std::string& method, Dict params, DevToolsCallback callback,
                std::optional<std::string> target_session = std::nullopt,
                bool retained_control = false, bool lossless_scalars = false);
  // |sending| runs right before the script goes to the page, once its document is found. The
  // deadline can end a command before that, and then the page saw nothing of it.
  void Evaluate(int owner, const std::string& expression, DevToolsCallback callback,
                const std::string& frame = "", bool utility = false,
                const std::string& assertion_matcher = "", std::function<void()> sending = {});
  void ResolveFramePath(int id, uint64_t generation, Dict message, size_t index,
                        const std::string& frame, std::function<void(Dict)> done,
                        std::function<void()> unavailable = {});
  void MapFramePoint(int id, const std::string& frame, double x, double y, double width,
                     double height, std::function<void(double, double)> done);
  Dict QueryOptions(bool metadata = false);
  void QueryNodesInWorld(int id, Dict message, bool to_utility,
                         std::function<void(const std::string&)> done);
  void QueryInspect(int id, Dict message, const std::string& body, bool utility, bool by_value,
                    DevToolsCallback callback, std::function<void()> sending = {});
  std::string QueryOptionsExpression(bool metadata = false);
  // All callers execute this expression over the already selected utility
  // nodes. Candidate aliases use only authored builtin engines and a single
  // aggregate work budget; registered selector factories are never reentered.
  std::string QueryDiagnosticExpression(Dict message, const std::string& nodes);
  std::string QueryExpression(Dict message);
  void EvaluateFixedNode(int id, Dict config, const std::string& expression,
                         DevToolsCallback callback);
#include "controllers/input/send_keys.inc"
#include "controllers/input/targeted_keyboard.inc"
#include "controllers/input/send_keys_sequence.inc"
#include "controllers/dom/scroll_controller.inc"
#include "controllers/input/select_text.inc"
#include "controllers/input/blur.inc"
#include "controllers/debugger/pristine_dispatch_source.inc"
#include "controllers/input/dispatch_event.inc"
#include "controllers/debugger/pristine_dispatch_actions.inc"
#include "controllers/input/input_value.inc"
  // What an action whose element is not in the page waits for, and whether the
  // wait is over because a snapshot ref named it; then the operation has failed.
  std::string DetachedWait(Dict config);
  bool SnapshotReferenceGone(int id);
  void LocatorAction(int id, std::uint64_t generation, const std::string& selector,
                     const std::string& action, const std::string& text, Dict config,
                     std::shared_ptr<InputWork> pointer_work = nullptr);
#include "controllers/dom/ax_controller.inc"
#include "controllers/dom/dom_semantic_controller.inc"
#include "controllers/dom/snapshot_reference_dispatch.inc"
#include "controllers/dom/snapshot_reference_controller.inc"
#include "controllers/debugger/native_debugger_controller.inc"
#include "controllers/workers/worker_controller.inc"
#include "controllers/workers/worker_session_retirement.inc"
#include "controllers/workers/worker_console.inc"
#include "controllers/workers/worker_console_publication.inc"
#include "controllers/workers/worker_target_lifetime.inc"
#include "controllers/media/media_emulation.inc"
#include "controllers/input/touch_input.inc"
#include "controllers/input/form_controller.inc"
#include "controllers/input/drag_controller.inc"
#include "controllers/input/file_chooser_controller.inc"
#include "controllers/artifacts/download_controller.inc"
#include "controllers/media/recording_controller.inc"
#include "controllers/media/streaming_controller.inc"
#include "controllers/dom/element_geometry.inc"
#include "controllers/dom/locator_predicate.inc"
#include "controllers/dom/aria_json.inc"
#include "controllers/artifacts/screenshot_assertion_scope.inc"
#include "controllers/artifacts/screenshot_assertion_capture.inc"
#include "controllers/artifacts/screenshot_assertion_sender.inc"
#include "controllers/artifacts/screenshot_assertion_view.inc"
#include "controllers/artifacts/artifact_view_lease.inc"
#include "controllers/artifacts/screenshot_comparison.inc"
#include "controllers/artifacts/artifact_config_inputs.inc"
#include "controllers/artifacts/artifact_navigation.inc"
#include "controllers/artifacts/artifact_documents.inc"
#include "controllers/artifacts/artifact_geometry.inc"
#include "controllers/artifacts/artifact_masks.inc"
#include "controllers/artifacts/screenshot_assertion_cleanup.inc"
#include "controllers/artifacts/screenshot_assertion_finalization.inc"
#include "controllers/lifecycle/crash_controller.inc"
#include "controllers/lifecycle/recovery_controller.inc"
#include "controllers/debugger/devtools_dispatch.inc"
#include "controllers/lifecycle/action_navigation.inc"
  bool Descendant(const std::string& child, const std::string& root);
  void NetworkActivity(const std::string& id);
#include "controllers/network/har_byte_source.inc"
  void NativeNetworkSend(const std::string& session, const std::string& method, Dict params,
                         suitecut::NetworkControls::Result callback, double deadline);
  void NativeFrameRequestSession(const std::string& request, const std::string& previous,
                                 const std::string& session);
  void NativeWorkerInitialRequestSession(const std::string& target, const std::string& parent,
                                         const std::string& child, const std::string& url);
  void AttributeInitialPopupRequest(Dict data);
  void NetworkEvent(const std::string& method, Dict data, const std::string& session);
  void BeginNavigation(int id, Dict message, const std::string& command, int timeout);
  void CheckNavigations();
  void ScheduleRecordingSnapshot(const std::string& id, int delay = 25);
  [[gnu::noinline]] void EmitFrame(double timestamp = Now(), bool clocked_capture = false);
  // Chrome-style windows have no offscreen paints; Chromium's screencast feeds
  // the same frame consumers (recording, streaming, the viewer) while one is active.
  bool chrome_screencast_ = false;
  double chrome_screencast_requested_ms_ = 0;
  void ChromeScreencastStart();
  void ChromeScreencastUpdate();
  void ChromeScreencastFrame(Dict params);
  // A windowed page an embedding app shows through a remote Core Animation
  // layer (page/layer_view.cc, macOS): its window, whether a view is attached
  // and whether the app shows it.
#if defined(__APPLE__)
  std::unique_ptr<suitecut::LayerWindow> layer_;
#endif
  bool layer_attached_ = false, layer_shown_ = false;
  // When the app last sent a press or key down (a person's input; agents'
  // comes through DevTools). A native menu opens only in answer to one.
  double layer_person_input_ms_ = 0;
  bool LayerPersonOpensMenu() const;
  bool LayerPage() const;
  // Gives |window| a layer window for this page; false where there are none.
  bool UseLayerWindow(CefWindowInfo& window);
  void LayerCommand(int id, Dict message);
  // Input a layer page takes as native events; true when it was sent.
  bool LayerInput(std::shared_ptr<InputWork> work, const std::string& method, Dict params);
  // An IME command for a layer page; true when it was handled.
  bool LayerIme(int id, Dict message);
  void LayerRetarget();
  // Closes a native menu open over this layer page.
  void LayerCloseMenus();
  void LayerClosed();
  void ValidateVisibilitySelectors(int id, uint64_t generation, Dict message);
#include "controllers/lifecycle/expectation_deadline.inc"
#include "controllers/lifecycle/assertion_deadline_source.inc"
  std::set<int> author_query_evaluations_;
  void QueryEvaluate(int id, uint64_t generation, Dict message);
  void RetryContext(int id);
  void Command(const std::string& line);
#include "controllers/lifecycle/page_activation_source.inc"
#include "controllers/lifecycle/sdk_browser_control.inc"
  void DispatchCommand(int id, Dict message, const std::string& command, double timeout);
#include "controllers/work/accepted_source_work.inc"
  void ReadCommands();
  Writer& writer_;
  Engine& engine_;
  const int page_id_;
  bool closing_page_ = false;
  std::string closed_reason_;
  std::map<std::string, uint64_t> degraded_;
  int width_, height_;
  const int capture_width_, capture_height_;
  double scale_;
  bool i420_;
  bool frame_transport_enabled_ = CefCommandLine::GetGlobalCommandLine()->GetSwitchValue(
                                      "suitecut-frame-transport") != "on-demand";
  int frame_width_ = 0, frame_height_ = 0, popup_width_ = 0, popup_height_ = 0, navigation_ = 0;
  int reported_view_width_ = 0, reported_view_height_ = 0;
  // The display a host shows this page on and where on it, in CSS pixels from the display's top
  // left corner's own coordinates. Without one the page's screen is its view.
  struct Screen {
    CefRect whole, available;
    int view_x = 0, view_y = 0;
  };
  std::optional<Screen> host_screen_;
  Screen ScreenOfPage() const;
  // The device metrics the page is given at its size, its context's, on the host's screen.
  Dict ViewMetrics() const;
  void SetViewMetrics(int id, std::function<void(bool)> done);
  void ScreenCommand(int id, Dict message);
  int frame_css_width_ = 0, frame_css_height_ = 0;
  bool renderer_failed_ = false;
  bool show_popup_ = false, ready_ = false, initial_loaded_ = false, deadline_timer_active_ = false;
  bool deadline_timer_passive_ = false;
  uint64_t deadline_timer_generation_ = 0;
  // Where a <select>'s open list is drawn, and how far that is from where Chromium has it: the
  // list opens where it fits on the page's screen, which can be larger than the view.
  CefRect popup_rect_;
  int popup_from_x_ = 0, popup_from_y_ = 0;
  std::vector<uint8_t> view_, popup_;
  uint64_t capture_clock_sequence_ = 0;
  SuiteCutCaptureClock native_paint_clocks_[2];
  std::atomic<double> native_audio_clock_offset_{std::numeric_limits<double>::quiet_NaN()};
  const bool timing_trace_ = std::getenv("SUITECUT_CAPTURE_TIMING_TRACE") != nullptr;
  std::optional<double> native_paint_timestamp_;
  uint64_t native_paints_ = 0;
  bool native_zero_copy_recording_ = false, native_view_stale_ = false;
  double last_view_delivery_ms_ = 0;
  // Shared sessions hide pages nobody needs (page/visibility.cc).
  const bool hide_unneeded_ = CefCommandLine::GetGlobalCommandLine()->GetSwitchValue(
                                  "suitecut-background-tabs") == "hidden";
  bool page_hidden_ = false, liveness_check_pending_ = false;
  // Set from when the page hides until it has painted again; within Repaint().
  bool unpainted_since_hidden_ = false, repainting_ = false;
  double live_until_ = 0;
  std::map<std::string, uint64_t> command_counts_;  // per command.action, for diagnostics
  // Body receipts and diagnostics reads in progress: the host's bookkeeping, which neither
  // shows a hidden page nor restarts a shown one's grace.
  std::set<int> bookkeeping_operations_;
  std::set<int> page_waits_;        // Commands that wait for the page (WaitsForPage).
  bool deadlines_ticking_ = false;  // inside Deadlines(): wakes wait for its end

 public:
  // Keeps the page drawn for at least `ms`, showing it first if it was hidden.
  void KeepLive(double ms = 30000);
  void CheckLiveness();

 private:
  // Whether something holds the page shown. `own_operations` is how many commands in progress
  // belong to the caller and do not count (a diagnostics read asking about the rest).
  bool NeedsLive(size_t own_operations = 0);
  bool NeedsAudio();
  void ScheduleLivenessCheck(double wait_ms);
  void SetPageHidden(bool hidden);
  void Repaint(PaintElementType type = PET_VIEW);
  void SetFocusEmulation(bool enabled);
  std::string recording_snapshot_pending_;
  double recording_snapshot_due_ms_ = 0;
  uint64_t recording_snapshot_token_ = 0;
#if defined(__APPLE__)
  // A shared session plays the sound it captures, which CEF mutes, so the
  // person still hears a page while a recording or stream takes its sound.
  std::mutex playback_mutex_;
  std::unique_ptr<suitecut::AudioMonitor> playback_;
  std::unique_ptr<suitecut::MacCapturePool> native_capture_pool_;
  std::shared_ptr<suitecut::MacCaptureFrame> native_capture_snapshot_;
  // An embedding app's viewer: each view paint goes to it as an IOSurface.
  std::unique_ptr<suitecut::SurfaceOutput> surface_output_;
  // The frame rate a viewer asked for while it is attached; 0 is the engine's.
  int view_frame_rate_ = 0;
  auto SurfaceOutputPaint(PaintElementType type, const CefAcceleratedPaintInfo& info) -> void;
#endif

  // Damage is relative to the previous CEF paint, including paints deliberately
  // withheld during screenshot leases. Recover with one complete snapshot.
  bool view_damage_valid_ = false, popup_damage_valid_ = false;
  std::atomic<bool> stopped_{false}, audio_valid_{false};
  SuiteCutAudioClock audio_clock_;
  std::mutex command_mutex_;
  std::condition_variable command_capacity_;
  int queued_commands_ = 0;
  SuiteCutOperationRegistry operations_;
  suitecut::FrameOwnership<FrameState> ownership_;
  std::map<std::string, FrameState>& frame_states_ = ownership_.frames();
  std::set<int> native_dom_getters_;
  suitecut::VisibilitySnapshotControls visibility_snapshots_;
  std::map<int, std::string> operation_frames_;
  std::map<int, std::string> operation_sessions_;
  // Each open child session and the frame it was opened for.
  const std::map<std::string, std::string>& sessions_ = ownership_.sessions();
  std::map<std::string, std::string> native_target_parents_;
  std::map<int, std::string> session_trees_;
  int next_devtools_ = 0;
  int diagnostic_network_enable_ = 0;  // 0 unseen, positive real dispatch, -1 reply observed.
  size_t diagnostic_messages_ = 0;
  size_t command_diagnostic_messages_ = 0;
  std::map<int, std::string> event_waiters_;
  std::deque<EventRecord> event_history_;
  size_t event_history_bytes_ = 0;
  uint64_t event_sequence_ = 0;
  std::string main_frame_id_, last_cef_load_url_;
  int bootstrap_tree_ = 0;
  std::map<int, DevToolsCall> devtools_;
  std::map<int, std::function<void()>> context_retries_;
  std::map<int, int> lost_context_retries_;
  std::map<int, Dict> artifact_configs_;
  std::map<int, uint64_t> artifact_attempts_;
  // How an element is scrolled into view, by attempt; this one leaves one that is in view.
  static constexpr uint64_t kNearestAlignment = 3;
  std::map<int, uint64_t> locator_attempts_;
  std::map<int, std::string> locator_logs_, locator_waits_;
  suitecut::ActionOutcomes action_outcomes_;
  // What an action set off (command "requests"), and the commands that wait for it to be answered.
  suitecut::ActionRequests action_requests_;
  std::map<int, double> action_request_waits_;
  std::map<int, Dict> action_request_messages_;
  void ActionRequestsCommand(int id, Dict message);
  void CheckActionRequests();
  // When a click asked to fall back to element.click() stops waiting.
  std::map<int, double> click_fallback_at_;
  // When an action's snapshot ref was first seen out of the page.
  std::map<int, double> stale_reference_since_;
  // Normalized locator plans by query and selector engines (see dom.cc).
  std::map<std::string, std::string> query_plans_;
  // Isolated-world documents that already hold a shared script (devtools.cc).
  std::set<std::string> shared_scripts_;
  // Commands whose replies skip the value tree, and the session each went to
  // (devtools.cc).
  std::map<int, std::string> raw_replies_;
  bool sharing_scripts_ = false;
  Dict ShareScripts(const std::string& method, Dict params, const std::string& session);
  std::map<int, std::string> expect_results_;
  std::map<int, double> first_observations_;
  std::map<int, Dict> lazy_queries_;
  std::set<int> count_queries_;
  std::map<int, std::pair<std::string, int>> count_contexts_;
  std::set<int> context_retry_queued_;
  std::map<int, std::set<std::string>> evaluation_groups_;
  std::map<int, UtilityWorld> utility_worlds_;
  bool dom_worlds_ = false, dom_worlds_settling_ = false, dom_worlds_release_posted_ = false;
  double dom_worlds_deadline_ = 0;
  std::vector<std::function<void()>> dom_world_waiters_;
  std::map<int, Navigation> navigations_;
  std::map<int, std::string> har_pending_;
  std::map<std::string, ActiveRequest> active_requests_;
  std::map<std::string, Document> documents_;

  std::map<int, ObjectHandle> handles_;
  std::unique_ptr<SuiteCutArtifactController> artifacts_;
  bool network_policy_ready_ = false;
  bool popup_initial_navigation_observed_ = false;
  suitecut::NativeNetworkPublicationResults network_publication_results_;
  std::set<int> network_publication_operations_;
  int network_context_id_ = 0;
  std::unique_ptr<suitecut::NativeRequestBodyReads> request_reads_;
  std::unique_ptr<suitecut::NativeResponseBodyReads> response_reads_;
  std::unique_ptr<suitecut::NativeResponseStreams> image_streams_;
  std::unique_ptr<suitecut::NativePrivateResponseSession> private_response_;
  bool private_response_ready_ = false;
  std::string private_response_error_;
  std::unique_ptr<suitecut::NetworkControls> network_;
  std::unique_ptr<SuiteCutDialogControls> dialogs_;
  std::unique_ptr<SuiteCutPersonPrompts> person_prompts_;
  SuiteCutAgentAuthTries agent_auth_tries_;
  std::map<int, NetworkCall> network_calls_;
#include "controllers/context/credential_source.inc"
#include "controllers/context/context_geolocation_source.inc"
#include "controllers/context/context_settings_source.inc"
#include "controllers/lifecycle/idle_emulation.inc"
#include "controllers/lifecycle/initial_navigation.inc"
  bool file_chooser_subscribed_ = false;
  Dict manual_drag_;
  std::map<int, std::shared_ptr<NativeDragWork>> drag_work_;
  std::map<int, std::function<void()>> form_clicks_;
  std::map<int, std::shared_ptr<SuiteCutUploadFiles>> form_uploads_;
  SuiteCutUploadStore upload_store_;
  std::map<std::string, SuiteCutPendingUpload> pending_uploads_;
  size_t pending_upload_bytes_ = 0;
  std::map<int, std::string> pending_handle_groups_;
  std::map<int, std::shared_ptr<InputWork>> input_work_;
  std::map<int, std::vector<std::string>> locator_modifiers_;
  std::deque<int> mouse_queue_, keyboard_queue_;
  int mouse_input_ = 0, keyboard_input_ = 0, mouse_buttons_ = 0, key_modifiers_ = 0;
  int pointer_modifiers_ = -1;  // a host pointer event's own modifiers, or -1
  double mouse_x_ = 0, mouse_y_ = 0;
  std::map<std::string, SuiteCutKey> pressed_keys_;
  int next_handle_ = 0;
  const std::string handle_namespace_;
  std::thread reader_;
  int reader_wake_[2] = {-1, -1};  // StopReader wakes ReadCommands through it
  CefRefPtr<CefBrowser> browser_;
  // Chrome style hands a tab opened from Chrome UI (new tab button, session
  // restore) the client of the tab beside it. That source keeps routing each
  // such browser's callbacks to a page of its own.
  int own_browser_id_ = 0;
  std::map<int, CefRefPtr<Source>> tabs_;
  CefRefPtr<Source> AdoptedTab(const CefRefPtr<CefBrowser>& browser);
  // A Chrome UI tab already has its own first document, like a popup, so it
  // skips the private initial empty document handshake. A tab a newPage asked
  // for opens on Chrome's New Tab page; it is ready only once on about:blank,
  // the first document every new page has.
  void AdoptChromeTab(bool blank) {
    initial_empty_document_ = false;
    initial_empty_ready_ = true;
    settings_bootstrap_ = false;
    blank_tab_ = blank;
  }
  bool blank_tab_ = false;
  CefRefPtr<CefRegistration> observer_;
  IMPLEMENT_REFCOUNTING(Source);
};

}  // namespace suitecut::browser
