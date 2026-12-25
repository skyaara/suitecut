// SPDX-License-Identifier: MIT
#include "page/source.h"
namespace suitecut::browser {
namespace {
// What a person's own browsing sends reads no frame's DOM world: a navigation, a raw protocol
// call, a viewer attaching, sizing its view and taking menus, dialogs and prompts, and the
// person's mouse and keys (the input command goes by coordinates and key names). The host's
// bookkeeping reads none either. Any other command may.
bool ReadsNoDomWorld(const std::string& command) {
  static const std::set<std::string_view> commands{
      "navigate",      "navigateFrame",  "reload",
      "historyBack",   "historyForward", "devtools",
      "diagnostics",   "networkBody",    "frameSubscription",
      "surfaceOutput", "layerView",      "cancel",
      "viewport",      "host",           "dialog",
      "bringToFront",  "input",          "frames",
      "screen",
  };
  return commands.contains(command);
}

// Whether a command waits for the page itself: for its script, for it to take input or to load. A
// page an open dialog has stopped does none of that until the dialog is answered.
bool WaitsForPage(const std::string& command) {
  static const std::set<std::string_view> commands{
      "evaluate",       "queryEvaluate",      "locator",        "form",
      "handle",         "snapshotReferences", "waitFor",        "input",
      "navigate",       "navigateFrame",      "reload",         "historyBack",
      "historyForward", "waitLoadState",      "waitNavigation", "waitFrameNavigation",
  };
  return commands.contains(command);
}

bool ElementState(const std::string& state) {
  static const std::set<std::string_view> states{"attached", "detached", "visible", "hidden",
                                                 "enabled",  "disabled", "checked", "editable"};
  return states.contains(state);
}

// Whether the element a selector names is in a state. One that is not there is detached, hidden
// and disabled. |state| is the element's own, as the queries read it (dom_query.h).
std::string ElementStateFunction(const std::string& name) {
  return "function(nodes,state){const name='" + name + "',e=nodes[0];" + R"JS(
if(!e)return ['detached','hidden','disabled'].includes(name);
if(name==='attached')return true;if(name==='detached')return false;
if(name==='hidden')return !state.visible;if(name==='disabled')return !state.enabled;
if(name!=='checked')return state[name]===true;
const c=e.localName==='label'&&e.control?e.control:e;if('checked' in c)return c.checked;
const v=c.getAttribute('aria-checked');if(v==='true'||v==='false')return v==='true';
throw new Error('Element is not a checkbox or radio button');})JS";
}

// Every command a page answers. Diagnostics count commands by name, and a name the page does
// not know is not counted, so a host cannot grow that table with names of its own.
bool KnownCommand(const std::string& command) {
  static const std::set<std::string_view> commands{
      "acknowledgeConsole",
      "artifact",
      "bindings",
      "bringToFront",
      "cancel",
      "claimConsoleArguments",
      "clock",
      "console",
      "continueAction",
      "continueEventPredicate",
      "continueURLPredicate",
      "coverage",
      "debugger",
      "devtools",
      "diagnostics",
      "dialog",
      "download",
      "emulation",
      "evaluate",
      "form",
      "frameSubscription",
      "frames",
      "gc",
      "handle",
      "har",
      "highlight",
      "historyBack",
      "historyForward",
      "host",
      "input",
      "layerView",
      "locator",
      "locatorHandlerRegister",
      "locatorHandlerRemove",
      "navigate",
      "navigateFrame",
      "network",
      "networkBody",
      "normalizeLocator",
      "pickLocator",
      "queryEvaluate",
      "recording",
      "recoverPage",
      "reload",
      "requests",
      "responseBody",
      "screen",
      "snapshotReferences",
      "streaming",
      "suggestLocator",
      "surfaceOutput",
      "urlPredicate",
      "viewport",
      "waitEvent",
      "waitEventPredicate",
      "waitFor",
      "waitForURL",
      "waitFrameNavigation",
      "waitLoadState",
      "waitNavigation",
      "waitTimeout",
      "websocket",
      "worker",
  };
  return commands.contains(command);
}
}  // namespace

auto Source::Command(const std::string& line) -> void {
  if (!browser_ || closing_page_) {
    auto parsed = CefParseJSON(line, JSON_PARSER_RFC);
    auto message = parsed ? parsed->GetDictionary() : nullptr;
    if (message) {
      Dict failure = CefDictionaryValue::Create();
      if (closing_page_) failure->SetString("code", "pageClosed");
      writer_.Reply(message->GetInt("id"), false, "Native page is closed", {}, nullptr, failure);
    } else
      writer_.ReleaseReply();
    return;
  }
  auto value = CefParseJSON(line, JSON_PARSER_RFC);
  auto message = value ? value->GetDictionary() : nullptr;
  if (!message || message->GetInt("version") != 1 || message->GetInt("id") < 1) {
    writer_.ReleaseReply();
    Error("Invalid native command");
    return;
  }
  const int id = message->GetInt("id");
  const auto command = message->GetString("command").ToString();
  const auto failed_action = message->GetString("action").ToString();
  // A hidden page is shown before any command runs: actions, waits and
  // captures need its frame clock. A viewer detaching or a subscription
  // ending is a command too, so the grace after it decides whether to hide.
  // A body receipt and a diagnostics read are the host's bookkeeping, not
  // work on the page: a site's beacons would otherwise keep it shown.
  const bool bookkeeping = command == "networkBody" || command == "diagnostics";
  if (!bookkeeping) KeepLive();
  if (!dom_worlds_ && !ReadsNoDomWorld(command)) WantDomWorlds();
  // Most commands show the page and restart its grace (page/visibility.cc); diagnostics
  // count them so a page that never hides says what keeps reaching it.
  if (KnownCommand(command))
    ++command_counts_[failed_action.empty() ? command : command + "." + failed_action];
  const bool failed_owner_control =
      (command == "debugger" && failed_action == "close") || command == "diagnostics" ||
      command == "recoverPage" || command == "frameSubscription" || command == "surfaceOutput" ||
      command == "layerView" || command == "continueEventPredicate" ||
      ((command == "waitEventPredicate" || command == "waitEvent") &&
       message->GetString("event") == "crash") ||
      command == "cancel" || command == "download" || command == "networkBody" ||
      command == "routeCallback" ||
      ((command == "streaming" || command == "recording") &&
       (failed_action == "status" || failed_action == "stop" || failed_action == "cancel"));
  if (command == "recoverPage" && native_websocket_policy_recovery_blocked_) {
    writer_.Reply(
        id, false,
        "Native WebSocket renderer ownership retired; recreate the page before routing again");
    return;
  }
  if (renderer_failed_ && !failed_owner_control) {
    writer_.Reply(id, false, "Browser renderer terminated");
    return;
  }
  if (std::getenv("SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS") && command_diagnostic_messages_++ < 4000)
    std::fprintf(stderr, "native command page=%d id=%d command=%.64s\n", page_id_, id,
                 command.c_str());
  if (operations_.Contains(id)) {
    writer_.ReleaseReply();
    Error("Duplicate active native command ID");
    return;
  }
  if (command == "claimConsoleArguments") {
    ClaimConsoleArguments(id, message);
    return;
  }
  if (command == "acknowledgeConsole") {
    AcknowledgeConsoleDelivery(id, message);
    return;
  }
  // Raw-frame observation stays outside the operation registry and does
  // not acquire an authored DOM/input operation or change rendering cadence.
  if (command == "frameSubscription") {
    if (message->GetType("enabled") != VTYPE_BOOL) {
      writer_.Reply(id, false, "Invalid native frame subscription");
      return;
    }
    frame_transport_enabled_ = message->GetBool("enabled");
    // Replace any queued pre-subscription frame before acknowledging a new
    // subscription. An already-writing packet precedes this ACK on stdout.
    if (frame_transport_enabled_ && !native_view_stale_) EmitFrame();
    writer_.Reply(id, true);
    if (frame_transport_enabled_) {
      // The cached frame may itself reach Node before the ACK. Request a
      // paint after it so a static page always resumes delivery.
      Repaint();
    }
    return;
  }
  // A layer page's view in an embedding app (page/layer_view.cc).
  if (command == "layerView") {
    LayerCommand(id, message);
    return;
  }
#if defined(__APPLE__)
  // An embedding app draws this page from IOSurfaces it receives on a Mach
  // port it checked in; `port: null` stops. Frames go only while the page
  // paints, so a static page costs nothing. `format` is "nv12" (the default)
  // or "bgra"; `fps`, 1 to 240, is the page's frame rate while the viewer is
  // attached, as fast as the viewer's display. The page goes back to the
  // engine's rate when the viewer goes.
  if (command == "surfaceOutput") {
    if (LayerPage() && message->GetType("port") != VTYPE_NULL) {
      writer_.Reply(id, false, "Native layer pages have no offscreen frames; attach a layer view");
      return;
    }
    if (message->GetType("port") == VTYPE_NULL) {
      surface_output_.reset();
      if (view_frame_rate_) {
        view_frame_rate_ = 0;
        browser_->GetHost()->SetWindowlessFrameRate(engine_.CaptureRate());
      }
      writer_.Reply(id, true);
      return;
    }
    const auto format_type = message->GetType("format");
    const auto format =
        format_type == VTYPE_STRING
            ? suitecut::SurfaceOutput::ParseFormat(message->GetString("format").ToString())
            : std::optional(suitecut::SurfaceOutput::Format::nv12);
    const auto fps_type = message->GetType("fps");
    const int fps = fps_type == VTYPE_INT ? message->GetInt("fps") : 0;
    if (message->GetType("port") != VTYPE_STRING ||
        (format_type != VTYPE_INVALID && format_type != VTYPE_STRING) || !format ||
        (fps_type != VTYPE_INVALID && fps_type != VTYPE_INT) ||
        (fps_type == VTYPE_INT && (fps < 1 || fps > 240))) {
      writer_.Reply(id, false, "Invalid native surface output");
      return;
    }
    std::string error;
    auto output =
        suitecut::SurfaceOutput::Open(message->GetString("port").ToString(), *format, error);
    if (!output) {
      writer_.Reply(id, false, error);
      return;
    }
    surface_output_ = std::move(output);
    if (fps != view_frame_rate_) {
      view_frame_rate_ = fps;
      browser_->GetHost()->SetWindowlessFrameRate(fps ? fps : engine_.CaptureRate());
    }
    writer_.Reply(id, true);
    // A static page paints nothing by itself; ask for one so the viewer
    // starts with a picture.
    Repaint();
    if (show_popup_) browser_->GetHost()->Invalidate(PET_POPUP);
    return;
  }
#endif
  if (command == "locatorHandlerRegister") {
    LocatorHandlerRegister(id, message);
    return;
  }
  if (command == "continueAction") {
    ContinueAction(id, message);
    return;
  }
  if (command == "continueURLPredicate") {
    ContinueURLPredicate(id, message);
    return;
  }
  if (command == "continueEventPredicate") {
    ContinueEventPredicate(id, message);
    return;
  }
  // Cancellation is control traffic: it never enters the operation registry.
  if (command == "cancel") {
    if (message->GetType("target") != VTYPE_INT || message->GetInt("target") < 1 ||
        message->GetInt("target") == id) {
      writer_.Reply(id, false, "Invalid cancellation target");
      return;
    }
    // A caller's cancel ends the whole snapshot, never just one child frame.
    reference_frame_batches_.erase(message->GetInt("target"));
    Complete(message->GetInt("target"), false, "Native operation canceled");
    writer_.Reply(id, true);
    return;
  }
  double timeout = 30000;
  if (message->HasKey("timeoutMs")) {
    if (message->GetType("timeoutMs") != VTYPE_INT || message->GetInt("timeoutMs") < 0 ||
        message->GetInt("timeoutMs") > 300000) {
      writer_.Reply(id, false, "Invalid native timeout");
      return;
    }
    timeout = message->GetInt("timeoutMs");
  }
  const auto binding_action = message->GetString("action").ToString();
  const bool binding_control =
      command == "bindings" &&
      (binding_action == "resolve" || binding_action == "argument" || binding_action == "stage");
  const bool recording_control = (command == "recording" || command == "streaming") &&
                                 (binding_action == "stop" || binding_action == "cancel");
  const bool handle_disposal_control =
      command == "handle" && (binding_action == "dispose" || binding_action == "disposeMany");
  const bool highlight_control =
      command == "highlight" && (binding_action == "hide" || binding_action == "claim");
  const auto operation =
      (command == "locatorHandlerRemove" || highlight_control || handle_disposal_control ||
       binding_control ||
       (command == "debugger" && (binding_action == "open" || binding_action == "close" ||
                                  binding_action == "resume" || binding_action == "stepOver" ||
                                  binding_action == "stepInto" || binding_action == "stepOut")) ||
       command == "recoverPage" || command == "networkBody" || recording_control)
          ? operations_.BeginControl(id, Now(), timeout)
          : operations_.Begin(id, Now(), timeout);
  if (!operation) {
    writer_.Reply(id, false, "Invalid or duplicate native operation");
    return;
  }
  WakeDeadlines();
  // The end of a bookkeeping command starts no grace either (Complete).
  if (bookkeeping) bookkeeping_operations_.insert(id);
  if (!engine_.TrackLocatorHandlerCommand(id, page_id_, operation->generation)) {
    Complete(id, false, "Duplicate native locator handler command ID");
    return;
  }
  if (command == "evaluate" || command == "queryEvaluate" || command == "locator" ||
      command == "input" || command == "form")
    network_publication_operations_.insert(id);
  const bool waits = WaitsForPage(command) && !handle_disposal_control;
  if (waits) page_waits_.insert(id);
  // Input still goes by: a person's keys and mouse at a viewer. A navigation, or a wait for one,
  // leaves the dialog behind.
  if (waits && dialogs_ && dialogs_->Stops() &&
      (command == "evaluate" || command == "queryEvaluate" || command == "locator" ||
       command == "form" || command == "handle" || command == "snapshotReferences" ||
       command == "waitFor")) {
    DialogStopped(id);
    return;
  }
  if (!PrepareSnapshotReferenceScope(id, message)) return;
  if (message->HasKey("locatorHandlerOrigin")) {
    double cap = 0;
    if (!engine_.LocatorHandlerAdmission(message, cap) ||
        (cap && (!operation->deadline_ms || operation->deadline_ms > cap) &&
         !operations_.BindOriginalDeadline(id, operation->generation, cap))) {
      Complete(id, false, "Native locator handler child admission is stale or expired");
      return;
    }
  }
  auto run = [this, id, message, command, timeout] {
    if (NativeTraceBegin(id, message, command, timeout)) return;
    DispatchCommand(id, message, command, timeout);
    if (suitecut::CurrentNativeWorkOrigin().locator_handler_invocation)
      if (const auto retry = context_retries_.find(id); retry != context_retries_.end()) {
        auto callback = retry->second;
        const auto origin = suitecut::CurrentNativeWorkOrigin();
        retry->second = [origin, callback = std::move(callback)] {
          const suitecut::NativeWorkOriginFrame scope(origin);
          callback();
        };
      }
  };
  if (!DeferForDomWorlds(id, run)) run();
}

auto Source::DispatchCommand(int id, Dict message, const std::string& command, double timeout)
    -> void {
  const auto operation = operations_.Get(id);
  if (!operation || !browser_ || closing_page_) return;
  if (SDKBrowserControl(id, operation->generation, message, command, timeout)) return;
  if (command == "locatorHandlerRemove") {
    LocatorHandlerRemove(id, message);
    return;
  }
  if (command == "highlight") {
    NativeHighlightCommand(id, message);
    return;
  }
  if (command == "pickLocator") {
    BeginLocatorPick(id, message);
    return;
  }
  if (command == "suggestLocator") {
    BeginLocatorSuggestion(id, message);
    return;
  }
  if (command == "normalizeLocator") {
    context_retries_[id] = [this, id, message] { BeginLocatorNormalization(id, message); };
    lazy_queries_[id] = message;
    BeginLocatorNormalization(id, message);
    return;
  }
  if (command == "snapshotReferences") {
    context_retries_[id] = [this, id, message] { BeginReferenceSnapshot(id, message); };
    lazy_queries_[id] = message;
    BeginReferenceSnapshot(id, message);
    return;
  }
  if (command == "recoverPage") {
    if (NativeVirtualTimeOwned()) {
      Complete(id, false,
               "Renderer recovery is unsupported while native current-document virtual time owns "
               "this target");
      return;
    }
    BeginRendererRecovery(id, message, static_cast<int>(timeout));
    return;
  }
  if (command == "waitTimeout") {
    if ((message->GetType("ms") != VTYPE_INT && message->GetType("ms") != VTYPE_DOUBLE) ||
        !std::isfinite(Number(message, "ms")) || Number(message, "ms") < 0) {
      Complete(id, false, "Invalid native wait duration");
      return;
    }
    operation_frames_[id] = FrameId(message);
    native_wait_until_[id] = Now() + Number(message, "ms");
    if (Number(message, "ms") == 0) Complete(id, true);
    return;
  }
  if (NativeVirtualTimeOwned() &&
      (command == "navigate" || command == "navigateFrame" || command == "reload" ||
       command == "historyBack" || command == "historyForward")) {
    Complete(id, false,
             "Navigation is unsupported while native current-document virtual time is installed");
    return;
  }
  if (command == "clock") {
    NativeVirtualTimeCommand(id, operation->generation, message);
    return;
  }
  if (command == "bringToFront") {
    NativeBringToFront(id, operation->generation);
    return;
  }
  if (command == "host") {
    HostCommand(id, message);
    return;
  }
  if (message->HasKey("nativeRootHandle") &&
      ((command != "queryEvaluate" && command != "handle") ||
       message->GetType("nativeRootHandle") != VTYPE_INT ||
       message->GetInt("nativeRootHandle") < 1 || message->GetType("query") != VTYPE_LIST ||
       message->HasKey("nativeHandle") || message->HasKey("framePath") ||
       (command == "handle" &&
        (message->GetString("action") != "create" || message->HasKey("expression") ||
         message->HasKey("function") || message->HasKey("queryFunction"))))) {
    Complete(id, false, "Invalid native scoped selector request");
    return;
  }
  // A wait for an element's state is a read of it that is taken again until it holds.
  if (command == "waitFor") {
    const auto state = message->GetType("state") == VTYPE_STRING
                           ? message->GetString("state").ToString()
                           : std::string("visible");
    if (state != "attached" && state != "detached" && state != "visible" && state != "hidden") {
      Complete(id, false, "Invalid native locator wait state");
      return;
    }
    locator_logs_[id] = "waiting until " + state + "\n - resolving " +
                        suitecut::InboundDisplay(suitecut::InboundString(message, "selector"));
    auto read = message->Copy(false);
    read->SetString("command", "queryEvaluate");
    read->SetBool("dom", true);
    read->SetBool("all", true);
    read->SetBool("elementState", true);
    read->SetBool("elementWait", true);
    read->SetBool("expectation", true);
    read->SetBool("strictDiagnostics", true);
    read->SetBool("isNot", false);
    read->SetString("function", "function(nodes,state){return {matches:(" +
                                    ElementStateFunction(state) + ")(nodes,state)};}");
    DispatchCommand(id, read, "queryEvaluate", timeout);
    return;
  }
  if (command == "queryEvaluate") {
    if (message->HasKey("nativeAssertionKind") &&
        (message->GetType("nativeAssertionKind") != VTYPE_STRING ||
         !suitecut::AssertionDeadlineControls::Supported(
             message->GetString("nativeAssertionKind").ToString()) ||
         !message->GetBool("dom") || !message->GetBool("expectation") ||
         !message->GetBool("all"))) {
      Complete(id, false, "Invalid native assertion deadline entry");
      return;
    }
    if ((message->HasKey("diagnosticExpressionJSON") &&
         message->GetType("diagnosticExpressionJSON") != VTYPE_STRING) ||
        (message->HasKey("strictDiagnostics") &&
         (message->GetType("strictDiagnostics") != VTYPE_BOOL ||
          (message->GetBool("strictDiagnostics") &&
           (!message->GetBool("dom") || !message->GetBool("expectation")))))) {
      Complete(id, false, "Invalid native query diagnostic request");
      return;
    }
    if (message->HasKey("visibilitySnapshot") &&
        (message->GetType("visibilitySnapshot") != VTYPE_BOOL ||
         (message->GetBool("visibilitySnapshot") &&
          (!message->GetBool("domGetter") || !message->GetBool("dom") ||
           !message->GetBool("immediate") || !message->GetBool("visibility") ||
           message->GetBool("all") || message->GetBool("count") ||
           message->GetBool("expectation") || message->GetBool("elementState") ||
           message->GetBool("stableState") || message->GetBool("accessibilitySnapshot") ||
           message->HasKey("handles"))))) {
      Complete(id, false, "Invalid native visibility snapshot request");
      return;
    }
    if (message->HasKey("domGetter")) {
      if (message->GetType("domGetter") != VTYPE_BOOL ||
          (message->GetBool("domGetter") &&
           (!message->GetBool("dom") || message->GetBool("count") ||
            message->GetBool("expectation")))) {
        Complete(id, false, "Invalid native DOM getter request");
        return;
      }
      if (message->GetBool("domGetter")) {
        if ((message->HasKey("strict") && message->GetType("strict") != VTYPE_BOOL) ||
            (message->HasKey("immediate") && message->GetType("immediate") != VTYPE_BOOL) ||
            (message->GetBool("immediate") && message->GetBool("all"))) {
          Complete(id, false, "Invalid native DOM getter strictness or immediate mode");
          return;
        }
        native_dom_getters_.insert(id);
      }
    }
    // Only the handle command's selector wait sets this, after checking it.
    if (message->HasKey("nativeSelectorWaitState")) {
      Complete(id, false, "Invalid native selector-wait internal field");
      return;
    }
    if (message->HasKey("nativeAccessibilitySnapshot") ||
        message->HasKey("nativeSemanticSnapshotJson") || message->HasKey("nativeQueryNodes") ||
        (message->HasKey("accessibilitySnapshot") &&
         message->GetType("accessibilitySnapshot") != VTYPE_BOOL) ||
        (message->HasKey("accessibilityBoxes") &&
         message->GetType("accessibilityBoxes") != VTYPE_BOOL) ||
        (message->HasKey("accessibilitySemantics") &&
         message->GetType("accessibilitySemantics") != VTYPE_BOOL)) {
      Complete(id, false, "Invalid native accessibility snapshot request");
      return;
    }
    if (message->HasKey("count") && message->GetType("count") != VTYPE_BOOL) {
      Complete(id, false, "Invalid native locator count snapshot");
      return;
    }
    const bool count = message->GetBool("count");
    const bool state = message->GetBool("elementState") && !message->HasKey("function");
    if (state && !ElementState(message->GetString("state").ToString())) {
      Complete(id, false, "Invalid native element state");
      return;
    }
    if (!count && !state && message->GetType("function") != VTYPE_STRING) {
      Complete(id, false, "Native locator evaluation requires a function");
      return;
    }
    auto config = message->Copy(false);
    if (message->GetBool("visibilitySnapshot")) {
      if (!visibility_snapshots_.Admit(id, operation->generation)) {
        Complete(id, false, "Invalid native visibility snapshot owner");
        return;
      }
      // This native mode has a fixed boolean result; arbitrary author
      // callbacks cannot be run against a replacement or absent document.
      config->SetString("function", "function(element,state){return !!state?.visible;}");
    }
    if (state) {
      config->SetBool("dom", true);
      config->SetBool("all", true);
      config->SetString("function", ElementStateFunction(message->GetString("state").ToString()));
    }
    if (count) {
      if (message->GetBool("expectation") || message->HasKey("handles")) {
        Complete(id, false, "Invalid native locator count snapshot");
        return;
      }
      count_queries_.insert(id);
      config->SetBool("all", true);
      config->SetBool("dom", true);
      config->SetString("function", "function(nodes){return ['primitive',nodes.length];}");
    }
    // First slice: a direct native utility-world scalar assertion with an
    // already admitted full document identity. Mixed/custom/fixed/frame-path
    // and accessibility captures retain the existing hard-error contract.
    const auto assertion_path = config->GetList("framePath");
    if (config->HasKey("nativeAssertionKind") &&
        ((assertion_path && assertion_path->GetSize()) || FrameId(config) != main_frame_id_ ||
         config->HasKey("nativeHandle") || config->HasKey("nativeRootHandle") ||
         config->HasKey("handles") || config->GetBool("accessibility") ||
         config->GetBool("accessibilitySnapshot") || QueryNeedsMainWorld(config) ||
         QueryNeedsIsolatedWorld(config) || QueryUsesMultipleWorlds(config)))
      config->Remove("nativeAssertionKind");
    if (config->GetBool("expectation") && !config->HasKey("nativeAssertionKind"))
      first_observations_[id] = Now() + 1000;
    if (const auto path = config->GetList("framePath"); path && path->GetSize())
      lazy_queries_[id] = config;
    context_retries_[id] = [this, id, generation = operation->generation, config] {
      QueryEvaluate(id, generation, config);
    };
    QueryEvaluate(id, operation->generation, config);
  } else if (command == "streaming") {
    StreamingCommand(id, operation->generation, message);
  } else if (command == "recording") {
    RecordingCommand(id, operation->generation, message);
  } else if (command == "console") {
    ConsoleCommand(id, message);
  } else if (command == "frames") {
    // The page's frames as a tree, in the shape of DevTools' Page.getFrameTree.
    std::set<std::string> listed;
    std::function<Dict(const std::string&)> tree = [&](const std::string& frame_id) {
      listed.insert(frame_id);
      auto info = CefDictionaryValue::Create();
      info->SetString("id", frame_id);
      const auto known = frame_states_.find(frame_id);
      if (known != frame_states_.end()) {
        if (!known->second.parent.empty()) info->SetString("parentId", known->second.parent);
        suitecut::InboundSetString(info, "name", known->second.name);
        info->SetString("url", known->second.url);
        info->SetString("securityOrigin", known->second.origin);
      }
      auto node = CefDictionaryValue::Create();
      node->SetDictionary("frame", info);
      auto children = CefListValue::Create();
      for (const auto& [child, state] : frame_states_)
        if (state.parent == frame_id && !listed.contains(child))
          children->SetDictionary(children->GetSize(), tree(child));
      if (children->GetSize()) node->SetList("childFrames", children);
      return node;
    };
    auto response = CefDictionaryValue::Create();
    response->SetDictionary("frameTree", tree(main_frame_id_));
    Complete(id, true, "", Json(response));
  } else if (command == "requests") {
    ActionRequestsCommand(id, message);
  } else if (command == "dialog") {
    // A page refused at creation has a browser for a moment but never gets
    // its dialog controls.
    if (!dialogs_) {
      Complete(id, false, "Native dialog page unavailable");
      return;
    }
    const auto action = message->GetString("action").ToString();
    if (action == "subscribe" && message->GetType("enabled") == VTYPE_BOOL) {
      dialogs_->Subscribe(message->GetBool("enabled"));
      Complete(id, true);
      return;
    }
    if (action == "list") {
      auto response = CefDictionaryValue::Create();
      response->SetList("dialogs", dialogs_->List());
      Complete(id, true, "", Json(response));
      return;
    }
    // The oldest waiting dialog, for a program that asks what is open instead of
    // subscribing: it has no dialog id to name.
    if (action == "handle" && message->GetType("accept") == VTYPE_BOOL &&
        (!message->HasKey("promptText") || message->GetType("promptText") == VTYPE_STRING)) {
      std::string error;
      const auto text = message->GetString("promptText").ToString();
      const bool ok = dialogs_->AnswerOldest(
          message->GetBool("accept"), message->HasKey("promptText") ? &text : nullptr, error);
      Complete(id, ok, error);
      return;
    }
    if (action != "answer" || message->GetType("dialogId") != VTYPE_STRING ||
        message->GetType("accept") != VTYPE_BOOL ||
        message->GetType("promptText") != VTYPE_STRING) {
      Complete(id, false, "Invalid native dialog command");
      return;
    }
    std::string error;
    const bool ok = dialogs_->Answer(message->GetString("dialogId"), message->GetBool("accept"),
                                     message->GetString("promptText"), error);
    Complete(id, ok, error);
  } else if (command == "bindings") {
    if (!bindings_) {
      Complete(id, false, "Native binding page unavailable");
      return;
    }
    if (message->GetString("action") == "argument") {
      Dict config;
      std::string error;
      if (!bindings_->PrepareArgument(id, message, config, error)) {
        Complete(id, false, error);
        return;
      }
      Handle(id, config);
      return;
    }
    bindings_->Command(id, message,
                       [this, id](bool ok, const std::string& error, const std::string& json) {
                         Complete(id, ok, error, json);
                       });
  } else if (command == "urlPredicate") {
    StartURLPredicate(id, operation->generation, message);
  } else if (command == "waitEventPredicate") {
    StartEventPredicate(id, operation->generation, message);
  } else if (command == "networkBody") {
    const bool accepted = network_ && network_->BodyAcknowledged(message->GetString("bodyId"),
                                                                 message->GetString("stage"));
    Complete(id, accepted, accepted ? "" : "Invalid native network body acknowledgement", "{}");
  } else if (command == "websocket") {
    const auto websocket_action = message->GetString("action").ToString();
    if (websocket_action.starts_with("routePayload") &&
        message->GetString("payloadScope") == "explicit") {
      NativeWebSocketExplicitPayloadCommand(id, operation->generation, message);
      return;
    }
    if (websocket_action == "routeRegister" || websocket_action == "routeUnregister" ||
        websocket_action == "routeUnregisterAll" || websocket_action == "routePolicyCommand" ||
        websocket_action.starts_with("routePayload")) {
      NativeWebSocketPolicyCommand(id, operation->generation, message);
      return;
    }
    if (message->GetString("action").ToString().starts_with("route")) {
      NativeWebSocketRouteCommand(id, operation->generation, message);
      return;
    }
    if (message->GetString("action") == "waitPredicate") {
      StartWebSocketPredicate(id, operation->generation, message);
      return;
    }
    if (!sockets_ || message->GetString("action") != "waitEvent" ||
        !sockets_->Wait(
            id, message->GetString("socketId"), message->GetString("event"),
            suitecut::DictionaryNumber(message, "afterSequence"), operation->deadline_ms,
            [this, id, generation = operation->generation](
                bool ok, Dict info, const std::vector<uint8_t>& bytes, const std::string& error) {
              if (!operations_.IsCurrent(id, generation)) return;
              if (!ok) {
                Complete(id, false, error);
                return;
              }
              auto result = CefDictionaryValue::Create();
              result->SetDictionary("info", info->Copy(false));
              result->SetString("payloadBase64", CefBase64Encode(bytes.data(), bytes.size()));
              Complete(id, true, "", Json(result));
            }))
      Complete(id, false, "Invalid or duplicate native WebSocket event wait");
  } else if (command == "har") {
    const auto action = message->GetString("action").ToString();
    if (action == "record") {
      std::string error;
      auto config = message->GetDictionary("options");
      const bool ok = engine_.har_recording().Configure(network_context_id_, config, error);
      Complete(id, ok, error, "{}");
      return;
    }
    if (action != "replay") {
      Complete(id, false, "Invalid native HAR action");
      return;
    }
    const auto registration = message->GetString("registrationId").ToString(),
               pattern = message->HasKey("url") ? message->GetString("url").ToString() : "**",
               not_found = message->HasKey("notFound") ? message->GetString("notFound").ToString()
                                                       : "abort";
    if (registration.empty() || pattern.empty() ||
        (not_found != "abort" && not_found != "fallback")) {
      Complete(id, false, "Invalid native HAR replay registration");
      return;
    }
    const auto admission_order = suitecut::NativeRouteRegistrationOrder::Reserve();
    if (!admission_order) {
      Complete(id, false, "Native route registration order exhausted");
      return;
    }
    har_pending_[id] = registration;
    engine_.har_files().Read(
        id, message->GetString("path"), operation->deadline_ms,
        [self = CefRefPtr<Source>(this), id, generation = operation->generation, registration,
         pattern, not_found, admission_order = *admission_order](
            suitecut::NativeHARReplayFiles::Replay replay, const std::string& error) {
          if (!self->operations_.IsCurrent(id, generation) || self->closing_page_) return;
          if (self->operations_.IsExpired(id, generation, Now())) {
            self->Complete(id, false, "Native HAR original command deadline exceeded");
            return;
          }
          if (!replay) {
            self->Complete(id, false, error);
            return;
          }
          self->network_->BindReplay(
              registration, pattern, std::move(replay), not_found == "fallback",
              [self, id, generation](bool ok, const std::string& reason) {
                if (!self->operations_.IsCurrent(id, generation)) return;
                if (self->operations_.IsExpired(id, generation, Now()))
                  self->Complete(id, false, "Native HAR original command deadline exceeded");
                else
                  self->Complete(id, ok, reason, "{}");
              },
              self->operations_.Get(id)->deadline_ms, false, admission_order);
        },
        not_found == "fallback");
  } else if (command == "network") {
    if (!network_) {
      Complete(id, false, "Native network session unavailable");
      return;
    }
    network_->Command(
        id, message,
        [this, id, generation = operation->generation](bool ok, const std::string& error,
                                                       const std::string& json) {
          if (operations_.IsCurrent(id, generation)) Complete(id, ok, error, json);
        },
        operation->deadline_ms, operation->generation, network_context_id_);
  } else if (command == "form") {
    if (message->GetString("action") == "dragTo") {
      NativeDragStart(id, operation->generation, message);
      return;
    }
    if (message->GetString("action") == "fileChooserSubscribe") {
      FileChooserSubscribe(id, message);
      return;
    }
    if (message->GetString("action") == "fileChooserElement") {
      FileChooserElement(id, message);
      return;
    }
    FormStart(id, operation->generation, message);
  } else if (command == "debugger") {
    NativeDeveloperCommand(id, message);
  } else if (command == "coverage") {
    NativeCoverageCommand(id, message);
  } else if (command == "artifact") {
    if (FrameId(message) != main_frame_id_) {
      Complete(id, false, "Native page artifacts require the main frame");
      return;
    }
    if (message->GetString("action") == "emulateIdleState") {
      NativeIdleBegin(id, operation->generation, message, operation->deadline_ms);
      return;
    }
    if (message->GetString("action") == "capturePrepare") {
      ArtifactInputPrepare(id, message);
      return;
    }
    if (message->GetString("action") == "captureCommit") {
      ArtifactInputCommit(id, message);
      return;
    }
    if (message->GetString("action") == "comparePrepare") {
      ScreenshotInputPrepare(id, message);
      return;
    }
    if (message->GetString("action") == "compareCommit") {
      ScreenshotInputCommit(id, message);
      return;
    }
    if (message->GetString("action") == "compareScreenshot") {
      ScreenshotComparisonStart(id, message);
      return;
    }
    artifact_configs_[id] = message->Copy(false);
    artifact_configs_[id]->SetInt("timeoutMs", static_cast<int>(timeout));
    context_retries_[id] = [this, id] { ArtifactStart(id); };
    ArtifactStart(id);
  } else if (command == "gc") {
    WithFrame(id, FrameId(message), [this, id](int) {
      DevTools(id, "HeapProfiler.collectGarbage", nullptr, [this, id](bool ok, const std::string&) {
        Complete(id, ok, ok ? "" : "Native garbage collection failed");
      });
    });
  } else if (command == "viewport") {
    if (artifacts_ && artifacts_->ViewportLocked()) {
      Complete(id, false, "Native viewport resize unavailable during screenshot rasterization");
      return;
    }
    // `width` and `height` are CSS pixels; `scale`, device pixels per CSS
    // pixel, is optional, and with it the size may be left out to keep it.
    const auto width_type = message->GetType("width"), height_type = message->GetType("height");
    const auto scale_type = message->GetType("scale");
    const bool sized = width_type != VTYPE_INVALID || height_type != VTYPE_INVALID;
    const int width = sized ? message->GetInt("width") : width_;
    const int height = sized ? message->GetInt("height") : height_;
    const double scale = scale_type == VTYPE_INT      ? message->GetInt("scale")
                         : scale_type == VTYPE_DOUBLE ? message->GetDouble("scale")
                                                      : scale_;
    if ((sized && (width_type != VTYPE_INT || height_type != VTYPE_INT)) || width < 1 ||
        height < 1 || (!sized && scale_type == VTYPE_INVALID) ||
        (scale_type != VTYPE_INVALID && scale_type != VTYPE_INT && scale_type != VTYPE_DOUBLE) ||
        !std::isfinite(scale) || scale < 0.25 || scale > 8) {
      Complete(id, false, "Invalid native viewport dimensions");
      return;
    }
    width_ = width;
    height_ = height;
    // A context that emulates a device keeps that device's scale.
    if (!context_settings_ || !context_settings_->device_scale) scale_ = scale;
    // Cached old-view bytes must not acquire the new view's CSS geometry.
    frame_css_width_ = frame_css_height_ = 0;
    const double applied = ViewMetrics()->GetDouble("deviceScaleFactor");
    SetViewMetrics(id, [this, id, width, height, applied](bool ok) {
      auto response = CefDictionaryValue::Create();
      response->SetInt("width", width);
      response->SetInt("height", height);
      response->SetDouble("scale", applied);
      Complete(id, ok, ok ? "" : "Native viewport resize failed", Json(response));
    });
  } else if (command == "screen") {
    ScreenCommand(id, message);
  } else if (command == "input") {
    if (message->GetString("kind") == "touch" && message->GetString("action") != "tap") {
      BeginTouch(id, message);
      return;
    }
    BeginInput(id, operation->generation, message);
  } else if (command == "navigateFrame" || command == "reload" || command == "historyBack" ||
             command == "historyForward" || command == "waitLoadState" || command == "waitForURL" ||
             command == "waitFrameNavigation") {
    BeginNavigation(id, message, command, static_cast<int>(timeout));
  } else if (command == "responseBody") {
    const auto session = message->GetString("session").ToString();
    const auto request = message->GetString("requestId").ToString();
    if (request.empty() ||
        (!session.empty() && !sessions_.contains(session) && !worker_sessions_.contains(session))) {
      Complete(id, false, "Native response context is unavailable");
      return;
    }
    const auto key = session + "\n" + request;
    const auto document = documents_.find(key);
    if (document == documents_.end()) {
      Complete(id, false, "Native response is no longer retained");
      return;
    }
    body_waiters_[id] = {key};
    CheckBodies();
  } else if (command == "navigate") {
    const auto url = message->GetString("url").ToString();
    if (!url.starts_with("https://") && !url.starts_with("http://")) {
      Complete(id, false, "Navigation requires HTTP(S)");
      return;
    }
    if (navigation_) {
      Complete(id, false, "Navigation already in progress");
      return;
    }
    navigation_ = id;
    browser_->GetMainFrame()->LoadURL(url);
  } else if (command == "devtools") {
    const auto method = message->GetString("method").ToString();
    if (method.starts_with("Input.") && NativeDropBusy()) {
      Complete(id, false, "Raw Input command conflicts with native drag completion ownership");
      return;
    }
    // Every SuiteCut page uses a CEF windowless view. Chromium's window
    // snapshot path dereferences the absent Aura platform window in OSR.
    const auto raw_params = message->GetDictionary("params");
    if (method == "Page.captureScreenshot" && raw_params &&
        raw_params->GetType("fromSurface") == VTYPE_BOOL && !raw_params->GetBool("fromSurface")) {
      Complete(id, false,
               "Page.captureScreenshot fromSurface:false requires a platform window; SuiteCut CEF "
               "offscreen pages support surface capture only");
      return;
    }
    if (method == "Emulation.setVirtualTimePolicy") {
      if (NativeVirtualTimeOwned()) {
        Complete(id, false, "Native virtual-time controller owns this target's policy");
        return;
      }
      native_virtual_time_raw_used_ = true;
    }
    if (NativeVirtualTimeOwned() &&
        (method == "Performance.disable" || method == "Page.disable" ||
         method == "Runtime.disable" || method == "Page.navigate" || method == "Page.reload" ||
         method == "Page.navigateToHistoryEntry")) {
      Complete(id, false,
               "This raw command conflicts with native current-document virtual-time ownership");
      return;
    }
    if (message->HasKey("frame") &&
        (message->GetType("frame") != VTYPE_STRING || message->GetString("frame").empty())) {
      Complete(id, false, "Invalid native Inspector frame identity");
      return;
    }
    if ((message->HasKey("frame") || method == "Page.getFrameTree") &&
        operations_.IsExpired(id, operation->generation, Now())) {
      Complete(id, false, "Native operation timed out");
      return;
    }
    const auto dispatch = [this, id, generation = operation->generation, message, method] {
      if (!operations_.IsCurrent(id, generation)) return;
      if ((message->HasKey("frame") || method == "Page.getFrameTree") &&
          operations_.IsExpired(id, generation, Now())) {
        Complete(id, false, "Native operation timed out");
        return;
      }
      const auto frame = frame_states_.find(FrameId(message));
      if (message->HasKey("frame") && frame == frame_states_.end()) {
        Complete(id, false, "Native frame detached or unavailable");
        return;
      }
      if (NativePristineRawLifecycleConflict(method, operation_sessions_[id])) {
        if (operations_.IsExpired(id, generation, Now())) {
          Complete(id, false, "Native operation timed out");
          return;
        }
        Complete(
            id, false,
            "Raw Runtime/Page disable conflicts with native pristine document lifecycle ownership");
        return;
      }
      if ((method == "DOM.enable" || method == "DOM.disable" || method.starts_with("Overlay.")) &&
          operations_.IsExpired(id, generation, Now())) {
        Complete(id, false, "Native operation timed out");
        return;
      }
      if (NativeRawOverlayConflict(operation_sessions_[id], method)) {
        Complete(id, false, "Raw Overlay mutation conflicts with native highlight ownership");
        return;
      }
      if (NativeRawDOM(id, generation, operation_sessions_[id], method,
                       operations_.Get(id)->deadline_ms))
        return;
      if (method.starts_with("Overlay.") && !method.starts_with("Overlay.get"))
        native_raw_overlay_sessions_.insert(operation_sessions_[id]);
      const auto loader = frame == frame_states_.end() ? std::string{} : frame->second.loader;
      const auto epoch =
          frame == frame_states_.end() ? uint64_t{} : frame->second.context_generation;
      const bool raw_debugger = method.starts_with("Debugger.");
      uint64_t raw_receipt = 0;
      if (raw_debugger) {
        if (operations_.IsExpired(id, generation, Now())) {
          Complete(id, false, "Native operation timed out");
          return;
        }
        const auto lease = operations_.Get(id);
        if (!lease) return;
        raw_receipt =
            NativeDebuggerDomains()->BeginRaw(operation_sessions_[id], method, lease->deadline_ms);
        if (!raw_receipt) {
          Complete(id, false,
                   "Raw Debugger command conflicts with native factory/coverage ownership, pending "
                   "physical work or bounded admission");
          return;
        }
      }
      if (operation_sessions_[id].empty() &&
          (method == "Network.disable" || method == "Network.enable"))
        NativeHARPrimaryReset();
      DevToolsCallback actual_reply = [this, id, generation, message, method, loader, epoch,
                                       raw_receipt](bool success, const std::string& json) {
        if (!operations_.IsCurrent(id, generation)) return;
        if (raw_receipt && operations_.IsExpired(id, generation, Now())) {
          Complete(id, false, "Native operation timed out");
          return;
        }
        if (method.starts_with("Overlay.") && operations_.IsExpired(id, generation, Now())) {
          Complete(id, false, "Native operation timed out");
          return;
        }
        if (success && method == "Page.getFrameTree") {
          const auto frame = frame_states_.find(FrameId(message));
          if (message->HasKey("frame") &&
              (frame == frame_states_.end() || frame->second.session != operation_sessions_[id] ||
               frame->second.loader != loader || frame->second.context_generation != epoch)) {
            Complete(id, false, "Native frame document changed during Inspector tree capture");
            return;
          }
          const auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
          std::string output;
          if (!suitecut::InspectorFrameTreeJSON(parsed ? parsed->GetDictionary() : nullptr,
                                                output)) {
            Complete(id, false, "Invalid native Inspector frame tree");
            return;
          }
          if (operations_.IsExpired(id, generation, Now())) {
            Complete(id, false, "Native operation timed out");
            return;
          }
          Complete(id, true, "", output);
          return;
        }
        if (success && method == "Overlay.disable")
          native_raw_overlay_sessions_.erase(operation_sessions_[id]);
        Complete(id, success, success ? "" : "DevTools command failed", json);
      };
      if (raw_debugger) {
        const auto operation = operations_.Get(id);
        if (!operation) {
          if (native_debugger_domains_) native_debugger_domains_->EndRaw(raw_receipt, false, false);
          return;
        }
        NativeDebuggerRawSend(id, raw_receipt, operation_sessions_[id], method,
                              message->GetDictionary("params"), operation->deadline_ms,
                              std::move(actual_reply));
      } else
        DevTools(id, method, message->GetDictionary("params"), std::move(actual_reply),
                 std::nullopt, false, method == "Page.getFrameTree");
    };
    if (message->HasKey("frame"))
      WithFrame(id, FrameId(message), [dispatch](int) { dispatch(); });
    else
      dispatch();
  } else if (command == "evaluate") {
    if (const auto path = message->GetList("framePath"); path && path->GetSize()) {
      ResolveFramePath(id, operation->generation, message, 0, FrameId(message),
                       [this, id, command, timeout](Dict resolved) {
                         DispatchCommand(id, resolved, command, timeout);
                       });
      return;
    }
    if (message->GetType("function") == VTYPE_STRING) {
      auto params = CefDictionaryValue::Create();
      params->SetString("functionDeclaration", message->GetString("function"));
      operation_frames_[id] = FrameId(message);
      const auto frame = frame_states_.find(FrameId(message));
      if (frame == frame_states_.end()) {
        Complete(id, false, "Native frame detached");
        return;
      }
      operation_sessions_[id] = frame->second.session;
      params->SetBool("awaitPromise", true);
      params->SetBool("returnByValue", true);
      params->SetBool("userGesture", true);
      evaluation_groups_[id].insert(operation_sessions_[id]);
      params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
      HandleArguments(id, message, params, true, [this, id, params] {
        DevTools(id, "Runtime.callFunctionOn", params,
                 [this, id](bool ok, const std::string& json) {
                   Complete(id, ok, ok ? "" : "Native handle argument evaluation failed", json);
                 });
      });
    } else {
      if (message->GetType("expression") != VTYPE_STRING) {
        Complete(id, false, "Evaluation requires an expression");
        return;
      }
      Evaluate(
          id, message->GetString("expression"),
          [this, id](bool success, const std::string& json) {
            Complete(id, success, success ? "" : "Native evaluation failed", json);
          },
          FrameId(message));
    }
  } else if (command == "waitNavigation") {
    navigation_waiters_.insert(id);
  } else if (command == "waitEvent") {
    const auto event = message->GetString("event").ToString();
    if (event != "frameattached" && event != "framenavigated" && event != "framedetached" &&
        event != "console" && event != "pageerror" && event != "crash" && event != "dialog" &&
        event != "dialogclosed" && event != "filechooser" && event != "download" &&
        event != "worker" && event != "workerclosed") {
      Complete(id, false, "Unsupported native event wait");
      return;
    }
    if (message->HasKey("afterSequence")) {
      const double after = message->GetType("afterSequence") == VTYPE_INT
                               ? message->GetInt("afterSequence")
                               : message->GetDouble("afterSequence");
      if ((message->GetType("afterSequence") != VTYPE_INT &&
           message->GetType("afterSequence") != VTYPE_DOUBLE) ||
          !std::isfinite(after) || after < 0 || std::floor(after) != after ||
          after > static_cast<double>(event_sequence_)) {
        Complete(id, false, "Invalid native event sequence");
        return;
      }
      for (const auto& record : event_history_)
        if (static_cast<double>(record.sequence) > after && record.event == event) {
          Complete(id, true, "", record.json);
          return;
        }
    }
    event_waiters_[id] = event;
    if (event == "crash") crash_wait_owners_.insert(id);
  } else if (command == "worker") {
    WorkerDispatch(id, message);
  } else if (command == "handle") {
    if (message->HasKey("nativeSelectorWaitState") || message->HasKey("nativeQueryNodes") ||
        message->HasKey("nativeFrameOwnerChild")) {
      Complete(id, false, "Invalid native selector-wait internal field");
      return;
    }
    if (message->HasKey("selectorState")) {
      const auto state = message->GetString("selectorState").ToString();
      if (message->GetType("selectorState") != VTYPE_STRING ||
          (state != "attached" && state != "visible") || message->GetString("action") != "create" ||
          message->GetType("query") != VTYPE_LIST || message->HasKey("expression") ||
          message->HasKey("function") || message->HasKey("queryFunction") ||
          message->GetBool("all") ||
          (message->HasKey("strict") && message->GetType("strict") != VTYPE_BOOL)) {
        Complete(id, false, "Invalid native selector-wait request");
        return;
      }
      if (!SelectorWaits().Admit(id, operation->generation)) {
        Complete(id, false, "Native selector-wait owner is closed, canceled or stale");
        return;
      }
      auto config = message->Copy(false);
      config->Remove("selectorState");
      config->SetString("nativeSelectorWaitState", state);
      config->SetBool("predicate", true);
      config->SetInt("pollInterval", 20);
      context_retries_[id] = [this, id, config] { Handle(id, config); };
      Handle(id, config);
    } else if (message->GetBool("predicate")) {
      auto config = message->Copy(false);
      context_retries_[id] = [this, id, config] { Handle(id, config); };
      Handle(id, config);
    } else
      Handle(id, message);
  } else if (command == "diagnostics") {
    auto response = CefDictionaryValue::Create();
    WorkerDiagnostics(response);
    if (network_) network_->Diagnostics(response);
    engine_.HTTPDiagnostics(response);
    response->SetInt("contextAuthenticationUpdates",
                     static_cast<int>(engine_.authentication().pending()));
    response->SetInt("contextAuthenticationPhysicalFences",
                     static_cast<int>(engine_.authentication().physical()));
    response->SetInt("contextAuthenticationTargets",
                     static_cast<int>(engine_.authentication().targets()));
    const auto& auth_receipt = engine_.authentication().LastReceipt();
    response->SetInt("contextAuthenticationReceiptOwner", auth_receipt.owner);
    response->SetDouble("contextAuthenticationReceiptDeadline", auth_receipt.deadline);
    response->SetDouble("contextAuthenticationReceiptAt", auth_receipt.at);
    if (credentials_) credentials_->Diagnostics(response);
    response->SetInt("pendingNetworkPublicationResults",
                     static_cast<int>(network_publication_results_.size()));
    response->SetDouble("pendingNetworkPublicationResultBytes",
                        static_cast<double>(network_publication_results_.bytes()));
    response->SetInt("pendingPrivateBodyQueuedReads",
                     private_response_ ? static_cast<int>(private_response_->waiting()) : 0);
    response->SetInt("pendingPrivateBodyInnerReceipts",
                     private_response_ ? static_cast<int>(private_response_->physical()) : 0);
    response->SetInt("privateBodyRecords",
                     private_response_ ? static_cast<int>(private_response_->records()) : 0);
    response->SetBool("privateBodySessionReady", private_response_ && private_response_->ready());
    if (private_response_) {
      response->SetString("privateBodyTargetId", private_response_->target());
      response->SetString("privateBodyInspectorSessionId", private_response_->session());
    }
    if (!private_response_error_.empty())
      response->SetString("privateBodyUnavailable", private_response_error_);
    auto liveness = CefDictionaryValue::Create();
    liveness->SetBool("hidden", page_hidden_);
    // Without this diagnostics command itself, as otherOperations below.
    liveness->SetInt("operations", static_cast<int>(operations_.Size()) - 1);
    // Whether anything but this command holds the page shown: the grace, another command, a
    // viewer, a frame subscriber, a recording, a stream or a trace taking screenshots.
    liveness->SetBool("needsLive", NeedsLive(1));
    liveness->SetDouble("graceLeftMs", std::max(0.0, live_until_ - Now()));
    liveness->SetBool("frameTransport", frame_transport_enabled_);
#if defined(__APPLE__)
    liveness->SetBool("surfaceOutput", static_cast<bool>(surface_output_));
#endif
    liveness->SetBool("layerShown", layer_shown_);
    auto counts = CefDictionaryValue::Create();
    for (const auto& [name, count] : command_counts_)
      counts->SetDouble(name, static_cast<double>(count));
    liveness->SetDictionary("commands", counts);
    response->SetDictionary("liveness", liveness);
    response->SetInt("pendingImageStreamCommands",
                     image_streams_ ? static_cast<int>(image_streams_->physical()) : 0);
    response->SetInt("imageStreamEntries",
                     image_streams_ ? static_cast<int>(image_streams_->entries()) : 0);
    response->SetDouble("imageStreamBytes",
                        image_streams_ ? static_cast<double>(image_streams_->bytes()) : 0);
    response->SetInt("pendingRequestBodyReads",
                     request_reads_ ? static_cast<int>(request_reads_->physical()) : 0);
    response->SetInt("pendingNetworkCommands", static_cast<int>(network_calls_.size()));
    response->SetBool("networkFatalPending", network_fatal_ && network_fatal_->pending());
    response->SetBool("networkFatalCloseRequested", network_fatal_ && network_fatal_->requested());
    auto degraded = CefDictionaryValue::Create();
    for (const auto& [message, count] : degraded_)
      degraded->SetDouble(message, static_cast<double>(count));
    response->SetDictionary("degraded", degraded);
    size_t expired_network = 0;
    for (const auto& [request, call] : network_calls_)
      if (call.expired) ++expired_network;
    response->SetInt("expiredNetworkCommands", static_cast<int>(expired_network));
    response->SetInt("pendingAXCaptures", static_cast<int>(ax_captures_.size()));
    response->SetInt("pendingAXPhysicalCommands", static_cast<int>(ax_physical_));
    response->SetInt("pendingMediaPhysicalCommands", static_cast<int>(native_media_physical_));
    response->SetInt("queuedMediaCommands", static_cast<int>(native_media_queue_.size()));
    response->SetDouble("pendingAXCaptureBytes", static_cast<double>(ax_capture_bytes_));
    response->SetInt("pendingBindingCommands", static_cast<int>(binding_calls_.size()));
    response->SetInt("pendingPageErrorCaptures",
                     page_errors_ ? static_cast<int>(page_errors_->Captures()) : 0);
    response->SetInt("pendingPageErrorPhysical",
                     page_errors_ ? static_cast<int>(page_errors_->Physical()) : 0);
    response->SetInt("nativeHandleDisposals",
                     handle_disposals_ ? static_cast<int>(handle_disposals_->Size()) : 0);
    response->SetInt("nativeHandleDisposalPhysical",
                     handle_disposals_ ? static_cast<int>(handle_disposals_->Physical()) : 0);
    response->SetInt("nativeHandleDisposalHandles",
                     handle_disposals_ ? static_cast<int>(handle_disposals_->Handles()) : 0);
    response->SetInt("nativeHandleDisposalFailures",
                     handle_disposals_ ? static_cast<int>(handle_disposals_->Failures()) : 0);
    response->SetInt("pageErrorRetainedBytes",
                     page_errors_ ? static_cast<int>(page_errors_->Bytes()) : 0);
    response->SetInt("pageErrorGroups",
                     page_errors_ ? static_cast<int>(page_errors_->Groups()) : 0);
    response->SetInt("nativeElementStates",
                     element_states_ ? static_cast<int>(element_states_->Size()) : 0);
    response->SetInt("nativeSelectorWaits",
                     selector_waits_ ? static_cast<int>(selector_waits_->Size()) : 0);
    response->SetInt("nativeSelectorWaitPhysical",
                     selector_waits_ ? static_cast<int>(selector_waits_->PhysicalSize()) : 0);
    response->SetInt("nativeOwnerFrameDocuments", static_cast<int>(owner_frame_documents_.size()));
    response->SetInt("nativeOwnerFrameGroups", static_cast<int>(OwnerFrameDocumentGroups()));
    response->SetInt(
        "nativeOwnerFramePhysical",
        owner_frame_controls_ ? static_cast<int>(owner_frame_controls_->PhysicalSize()) : 0);
    response->SetInt("nativeOwnerFrameProcessPhysical",
                     static_cast<int>(suitecut::OwnerFrameControls::ProcessPhysicalSize()));
    response->SetInt("nativeElementStatePhysical",
                     element_states_ ? static_cast<int>(element_states_->PhysicalSize()) : 0);
    response->SetInt("nativeElementStateReleases",
                     element_states_ ? static_cast<int>(element_states_->Pending()) : 0);
    response->SetInt("bindingControlOperations", static_cast<int>(operations_.Controls()));
    if (bindings_) bindings_->Diagnostics(response);
    response->SetInt("pendingUploadGroups", static_cast<int>(pending_uploads_.size()));
    response->SetInt("pendingUploadBytes", static_cast<int>(pending_upload_bytes_));
    response->SetInt("activeHandles", static_cast<int>(handles_.size()));
    response->SetInt("nativeDOMGetters", static_cast<int>(native_dom_getters_.size()));
    response->SetInt("nativeElementBounds", static_cast<int>(element_bounds_operations_.size()));
    response->SetInt("nativeLocatorPredicates",
                     static_cast<int>(locator_predicate_operations_.size()));
    response->SetInt("nativeAriaJSON", static_cast<int>(aria_json_operations_.size()));
    response->SetInt("nativeVisibilitySnapshots", static_cast<int>(visibility_snapshots_.Size()));
    RendererRecoveryDiagnostics(response);
    response->SetInt("pausedActions", static_cast<int>(action_pauses_.Size()));
    response->SetInt("pendingURLWaits", static_cast<int>(url_waits_.size()));
    response->SetInt("pendingURLPredicates", static_cast<int>(url_predicates_.Size()));
    response->SetInt("pendingConsoleArguments", static_cast<int>(console_arguments_.size()));
    response->SetInt("consoleArgumentBytes", static_cast<int>(console_argument_bytes_));
    response->SetInt("consoleMessages", static_cast<int>(console_journal_.Size()));
    response->SetInt("consoleJournalBytes", static_cast<int>(console_journal_.Bytes()));
    response->SetInt("pageErrors", static_cast<int>(page_error_journal_.Size()));
    response->SetInt("pageErrorJournalBytes", static_cast<int>(page_error_journal_.Bytes()));
    response->SetInt("pendingConsoleMaterializations",
                     static_cast<int>(console_materializations_.size()));
    response->SetInt("pendingEventPredicates", static_cast<int>(event_predicates_.Size()));
    response->SetInt("eventPredicateBytes", static_cast<int>(event_predicates_.PendingBytes()));
    response->SetInt("dialogs", dialogs_ ? static_cast<int>(dialogs_->Size()) : 0);
    response->SetInt("pendingFirstObservations", static_cast<int>(first_observations_.size()));
    response->SetInt("lazyQueries", static_cast<int>(lazy_queries_.size()));
    response->SetInt("countQueries", static_cast<int>(count_queries_.size()));
    response->SetInt("countContexts", static_cast<int>(count_contexts_.size()));
    response->SetInt("pendingChildBootstraps", static_cast<int>(pending_child_bootstraps_.size()));
    response->SetInt("contextRetryQueued", static_cast<int>(context_retry_queued_.size()));
    response->SetInt("nativeScreenshotAssertionScopes",
                     int(screenshot_assertion_retirement_.Size()));
    response->SetInt("nativeScreenshotAssertionPhysical",
                     int(screenshot_assertion_retirement_.Physical()));
    response->SetInt("artifacts", artifacts_ ? static_cast<int>(artifacts_->Size()) : 0);
    NativePristineFactories().Diagnostics(response);
    response->SetInt("pristineDispatchSourceContexts", native_pristine_contexts_.size());
    response->SetInt("pristineDispatchKnownContexts", native_pristine_seen_.Count());
    response->SetInt("pristineDispatchSourceSessions", native_pristine_sessions_.size());
    if (native_debugger_domains_) native_debugger_domains_->Diagnostics(response);
    NativeDeveloperDiagnostics(response);
    if (native_coverage_) native_coverage_->Diagnostics(response);
    response->SetInt("artifactPhysicalCapture",
                     artifacts_ ? static_cast<int>(artifacts_->PhysicalCount()) : 0);
    response->SetInt("nativeTracePhaseJobs",
                     native_trace_phases_ ? int(native_trace_phases_->Size()) : 0);
    response->SetDouble("nativeTracePNGReadbacks", double(native_trace_png_readbacks_));
    response->SetDouble("nativeTraceARIAReadbacks", double(native_trace_aria_readbacks_));
    response->SetInt("artifactDocumentJobs", static_cast<int>(artifact_document_work_.size()));
    response->SetInt("artifactDocumentContexts", static_cast<int>(ArtifactDocumentContextCount()));
    response->SetInt("formClicks", static_cast<int>(form_clicks_.size()));
    response->SetInt("temporaryUploadBytes", static_cast<int>(upload_store_.Bytes()));
    response->SetInt("temporaryUploadInputs", static_cast<int>(upload_store_.Inputs()));
    response->SetInt("pendingHandles", static_cast<int>(pending_handle_groups_.size()));
    response->SetInt("evaluationGroups", static_cast<int>(evaluation_groups_.size()));
    response->SetInt("nativeHighlights",
                     native_highlights_ ? static_cast<int>(native_highlights_->Active()) : 0);
    response->SetInt("nativeHighlightResidents",
                     native_highlights_ ? static_cast<int>(native_highlights_->Resident()) : 0);
    response->SetInt("nativeHighlightPhysical", static_cast<int>(native_highlight_calls_.size()));
    response->SetInt("nativeHighlightProcessPhysical",
                     static_cast<int>(NativeHighlightProcessPhysical()));
    response->SetInt("nativeDOMDomainOwners",
                     native_dom_domains_ ? static_cast<int>(native_dom_domains_->Owners()) : 0);
    response->SetInt("nativeDOMDomainPhysical",
                     native_dom_domains_ ? static_cast<int>(native_dom_domains_->Physical()) : 0);
    response->SetInt(
        "nativeDOMDomainReleases",
        native_dom_domains_ ? static_cast<int>(native_dom_domains_->PendingReleases()) : 0);
    response->SetInt("nativeSnapshotReferenceDispatches",
                     static_cast<int>(reference_dispatch_.Pending()));
    response->SetInt("nativeSnapshotReferenceProcessDispatches",
                     static_cast<int>(suitecut::SnapshotReferenceDispatch::ProcessPending()));
    response->SetInt("nativeSnapshotFrameBatches",
                     static_cast<int>(reference_frame_batches_.size()));
    response->SetInt("nativeSnapshotReferences",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Active()) : 0);
    response->SetInt("nativeSnapshotReferenceResidents",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Resident()) : 0);
    response->SetInt("nativeSnapshotReferenceGroups",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Groups()) : 0);
    response->SetInt("nativeSnapshotReferenceBytes",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Bytes()) : 0);
    response->SetInt(
        "nativeSnapshotReferenceInstalls",
        snapshot_references_ ? static_cast<int>(snapshot_references_->InstallPhysical()) : 0);
    response->SetInt("nativeSnapshotReferenceReleases",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Physical()) : 0);
    response->SetInt("nativeSnapshotReferenceBorrows",
                     snapshot_references_ ? static_cast<int>(snapshot_references_->Borrows()) : 0);
    response->SetInt("nativeSnapshotReferenceProcessInstalls",
                     static_cast<int>(suitecut::SnapshotReferences::GlobalInstallPhysical()));
    response->SetInt("nativeSnapshotReferenceProcessReleases",
                     static_cast<int>(suitecut::SnapshotReferences::GlobalReleasePhysical()));
    response->SetInt("nativeSnapshotReferenceProcessResidents",
                     static_cast<int>(suitecut::SnapshotReferences::GlobalResident()));
    response->SetDictionary("nativeVirtualTime", NativeVirtualTimeInfo());
    response->SetInt("pendingDevTools", static_cast<int>(devtools_.size()));
    response->SetInt("queuedDevTools", static_cast<int>(devtools_dispatch_.size()));
    response->SetInt("queuedDevToolsBytes", static_cast<int>(devtools_dispatch_bytes_));
    response->SetInt("otherOperations", static_cast<int>(operations_.Size()) - 1);
    response->SetInt("frames", static_cast<int>(frame_states_.size()));
    response->SetInt("sessions", static_cast<int>(sessions_.size()));
    response->SetInt("pendingSessionTrees", static_cast<int>(session_trees_.size()));
    response->SetInt("navigations", static_cast<int>(navigations_.size()));
    response->SetInt("actionNavigations", static_cast<int>(action_navigations_.size()));
    int action_navigation_intents = 0;
    for (const auto& [owner, wait] : action_navigations_)
      action_navigation_intents += static_cast<int>(wait.intents.size());
    response->SetInt("actionNavigationIntents", action_navigation_intents);
    response->SetInt("bodyWaits", static_cast<int>(body_waiters_.size()));
    response->SetInt("activeRequests", static_cast<int>(active_requests_.size()));
    response->SetInt("documentResponses", static_cast<int>(documents_.size()));
    response->SetInt(
        "pendingDocumentResponses",
        static_cast<int>(std::count_if(documents_.begin(), documents_.end(),
                                       [](const auto& row) { return !row.second.finished; })));
    response->SetInt("eventHistoryBytes", static_cast<int>(event_history_bytes_));
    int default_contexts = 0, dom_contexts = 0;
    for (const auto& [frame, state] : frame_states_) {
      if (state.context) ++default_contexts;
      if (state.utility_context) ++dom_contexts;
    }
    response->SetInt("defaultContexts", default_contexts);
    response->SetInt("domContexts", dom_contexts);
    response->SetInt("pendingDomWorlds", static_cast<int>(utility_worlds_.size()));
    response->SetInt("inputWork", static_cast<int>(input_work_.size()));
    response->SetInt("pendingSendKeysPhysicalCommands",
                     static_cast<int>(send_keys_physical_count_));
    response->SetInt("retainedSendKeysOwners", static_cast<int>(send_keys_physical_.size()));
    response->SetInt("queuedInput", static_cast<int>(mouse_queue_.size() + keyboard_queue_.size()));
    response->SetInt("pressedKeys", static_cast<int>(pressed_keys_.size()));
    response->SetInt("keyModifiers", key_modifiers_);
    response->SetInt("mouseButtons", mouse_buttons_);
    response->SetInt("nativeDragOperations", static_cast<int>(drag_work_.size()));
    response->SetInt("nativeDragCompletionRecords",
                     native_drop_ ? static_cast<int>(native_drop_->Retained()) : 0);
    response->SetInt("nativeDragCompletionCallbacks",
                     static_cast<int>(native_drop_transport_.size()));
    response->SetInt("nativeDragCompletionClosing",
                     native_drop_ ? static_cast<int>(native_drop_->Closing()) : 0);
    response->SetBool("nativeDragCompletionAdmissionFailed", native_drop_failed_owner_ != 0);
    response->SetInt("nativeDragGlobalRetainedRecords",
                     static_cast<int>(NativeDropBudget()->records));
    response->SetDouble("nativeDragGlobalRetainedBytes",
                        static_cast<double>(NativeDropBudget()->bytes));
    response->SetBool("nativeManualDragActive", manual_drag_ != nullptr);
    response->SetInt("pendingTouchPhysicalCommands",
                     native_touch_ ? static_cast<int>(native_touch_->physical()) : 0);
    response->SetInt("queuedTouchCommands",
                     native_touch_ ? static_cast<int>(native_touch_->queued()) : 0);
    response->SetInt("contextSettingsTargets",
                     settings_page_ ? static_cast<int>(settings_page_->targets()) : 0);
    response->SetInt("contextSettingsPending",
                     settings_page_ ? static_cast<int>(settings_page_->pending()) : 0);
    response->SetBool("contextSettingsPhysical", settings_page_ && settings_page_->physical());
    response->SetInt("geolocationTargets", static_cast<int>(engine_.geolocation().targets()));
    response->SetInt("geolocationUpdates", static_cast<int>(engine_.geolocation().pending()));
    response->SetInt("geolocationLogicalUpdates",
                     static_cast<int>(engine_.geolocation().logical()));
    response->SetInt("geolocationInFlight", static_cast<int>(engine_.geolocation().inFlight()));
    response->SetString("initialDocumentURL", initial_document_url_);
    response->SetString("initialDocumentState", initial_document_state_);
    response->SetString("initialCEFFrame", initial_cef_frame_);
    response->SetInt("initialDocumentHistory", initial_document_history_);
    response->SetInt("initialExecutionContext", initial_execution_context_);
    response->SetBool("initialHistoryCandidate", initial_history_candidate_);
    response->SetInt("initialHistoryEntry", initial_history_entry_);
    response->SetBool("touchEnabled", native_touch_ && native_touch_->enabled());
    response->SetBool("touchContactHeld", native_touch_ && native_touch_->held());
    // A <select>'s open list: where in the view it is drawn, in CSS pixels.
    if (show_popup_) {
      auto list = CefDictionaryValue::Create();
      list->SetInt("x", popup_rect_.x);
      list->SetInt("y", popup_rect_.y);
      list->SetInt("width", popup_rect_.width);
      list->SetInt("height", popup_rect_.height);
      response->SetDictionary("openList", list);
    }
    Complete(id, true, "", Json(response));
  } else if (command == "locator") {
    const auto selector = suitecut::InboundDisplay(suitecut::InboundString(message, "selector"));
    const auto action = message->GetString("action").ToString();
    if (selector.empty() ||
        (action != "click" && action != "tap" && action != "hover" &&
         action != "scrollIntoViewIfNeeded" && action != "selectText" && action != "fill" &&
         action != "clear" && action != "focus" && action != "blur" && action != "dispatchEvent" &&
         action != "inputValue" && action != "boundingBox" && action != "waitForFunction" &&
         action != "ariaSnapshotJSON" && action != "press" && action != "type" &&
         action != "sendKeys") ||
        ((action == "fill" || action == "type" || action == "sendKeys") &&
         message->GetType("value") != VTYPE_STRING)) {
      Complete(id, false, "Invalid native locator action");
      return;
    }
    if (action == "tap" && (!native_touch_ || !native_touch_->enabled())) {
      Complete(id, false, "Touchscreen requires enabled native touch emulation (hasTouch)");
      return;
    }
    if ((action == "waitForFunction" || action == "ariaSnapshotJSON") &&
        (message->HasKey("nativeQueryNodes") || message->HasKey("formNode") ||
         message->HasKey("nativeAccessibilitySnapshot") ||
         message->HasKey("nativeSemanticSnapshotJson"))) {
      Complete(id, false, "Invalid native locator predicate internal field");
      return;
    }
    auto config = message->Copy(false);
    const auto text = action == "clear" ? std::string() : config->GetString("value").ToString();
    if (config->HasKey("diagnosticExpressionJSON") &&
        config->GetType("diagnosticExpressionJSON") != VTYPE_STRING) {
      Complete(id, false, "Invalid native action diagnostic expression");
      return;
    }
    if ((config->HasKey("pauseBeforeStable") &&
         config->GetType("pauseBeforeStable") != VTYPE_BOOL) ||
        (config->GetBool("pauseBeforeStable") &&
         (config->GetType("clientToken") != VTYPE_STRING ||
          config->GetString("clientToken").ToString().empty()))) {
      Complete(id, false, "Invalid native action hook identity");
      return;
    }
    if (action == "click" || action == "tap" || action == "hover" || action == "fill" ||
        action == "clear" || action == "focus" || action == "press" || action == "type" ||
        action == "sendKeys")
      action_outcomes_.Began(id);
    locator_logs_[id] = action + " action" + (config->GetBool("trial") ? " (trial run)" : "") +
                        "\n - resolving " + selector;
    if (action == "click" && config->HasKey("fallbackAfterMs") && !config->GetBool("trial"))
      click_fallback_at_[id] = Now() + std::clamp(Number(config, "fallbackAfterMs"), 0.0, 120000.0);
    if (config->HasKey("nativeHandle")) {
      if (config->GetType("nativeHandle") != VTYPE_INT) {
        Complete(id, false, "Invalid native element handle");
        return;
      }
      const auto handle = handles_.find(config->GetInt("nativeHandle"));
      if (handle == handles_.end()) {
        Complete(id, false, MissingHandle(config->GetInt("nativeHandle")));
        return;
      }
      config->SetString("frame", handle->second.frame_id);
    }
    if (config->HasKey("modifiers")) {
      auto modifiers = config->GetList("modifiers");
      if (!modifiers) {
        Complete(id, false, "Invalid native input modifiers");
        return;
      }
      for (size_t index = 0; index < modifiers->GetSize(); ++index) {
        auto key = modifiers->GetType(index) == VTYPE_STRING
                       ? SuiteCutDescribeKey(modifiers->GetString(index), 0)
                       : std::nullopt;
        if (!key || !key->modifier) {
          Complete(id, false, "Invalid native input modifier");
          return;
        }
      }
      SetupLocatorModifiers(id, config);
    }
    context_retries_[id] = [this, id, generation = operation->generation, selector, action, text,
                            config] {
      LocatorAction(id, generation, selector, action, text, config);
    };
    LocatorAction(id, operation->generation, selector, action, text, config);
  } else
    Complete(id, false, "Unknown native command");
}

auto Source::ReadCommands() -> void {
  SuiteCutCommandFramer framer;
  static char buffer[1 << 16];
  // Why the stream ended early, if it did. Reporting it closes the page, which
  // is UI work, so it travels with the close below.
  const char* failure = nullptr;
  while (!stopped_) {
    // Sleeps until input arrives or StopReader writes the wake pipe. Without
    // a wake pipe it looks at stopped_ every 100 ms instead.
    const bool wakeable = reader_wake_[0] >= 0;
    pollfd fds[2]{{STDIN_FILENO, POLLIN, 0}, {reader_wake_[0], POLLIN, 0}};
    if (poll(fds, wakeable ? 2 : 1, wakeable ? -1 : 100) <= 0 || !fds[0].revents) continue;
    const auto size = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (size < 0 && errno == EINTR) continue;
    if (size <= 0) break;
    if (!framer.Push(std::string_view(buffer, static_cast<size_t>(size)), [this](std::string line) {
          // Pause the pipe reader at the UI-work bound. Load is backpressure,
          // not malformed input; the OS pipe then bounds transport buffering.
          {
            std::unique_lock<std::mutex> lock(command_mutex_);
            command_capacity_.wait(lock, [this] { return stopped_ || queued_commands_ < 64; });
            if (stopped_) return false;
            ++queued_commands_;
          }
          suitecut::AcceptedPostReceipt native_post(engine_.AcceptedReader());
          if (!writer_.ReserveReply(stopped_)) {
            {
              std::lock_guard<std::mutex> lock(command_mutex_);
              --queued_commands_;
            }
            command_capacity_.notify_one();
            return false;
          }
          const auto native_reader = engine_.AcceptedReader();
          const auto native_ticket = native_post.Ticket();
          auto task = new Task([self = CefRefPtr<Source>(this), line = std::move(line),
                                native_reader, native_ticket] {
            {
              std::lock_guard<std::mutex> lock(self->command_mutex_);
              --self->queued_commands_;
            }
            self->command_capacity_.notify_one();
            {
              const suitecut::AcceptedRouteFrame native_route(native_reader, native_ticket,
                                                              self->engine_.AcceptedSourceTicket());
              self->engine_.Route(line);
            }
            self->writer_.WorkChanged();
          });
          native_post.AboutToPost();
          const bool native_posted = CefPostTask(TID_UI, task);
          native_post.Returned(native_posted);
          writer_.WorkChanged();
          if (!native_posted) {
            writer_.ReleaseReply();
            {
              std::lock_guard<std::mutex> lock(command_mutex_);
              --queued_commands_;
            }
            command_capacity_.notify_one();
            return false;
          }
          return true;
        })) {
      if (!stopped_) failure = "Invalid or rejected native command stream";
      stopped_ = true;
    }
  }
  if (!stopped_ && !framer.End()) failure = "Truncated native command stream";
  if (!CefPostTask(TID_UI, new Task([self = CefRefPtr<Source>(this), failure] {
                     if (failure) self->Error(failure);
                     self->engine_.LocatorHandlerChannelClosed();
                     self->engine_.CloseAll();
                   })) &&
      failure) {
    // UI is shutting down and takes no more work. Queue the packet alone on
    // the locked writer; the page state Error() reads belongs to the UI thread.
    ErrorPacket(failure);
  }
}

}  // namespace suitecut::browser
