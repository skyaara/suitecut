// SPDX-License-Identifier: MIT
#include "page/source.h"
namespace suitecut::browser {
auto Source::ToolEventWanted(const std::string& method) -> bool {
  // Chrome hands DevTools whole console messages, exceptions and paused
  // requests; every one is passed on whole, whatever its size.
  return method == "Emulation.virtualTimeBudgetExpired" || method == "Page.frameAttached" ||
         method == "Page.frameNavigated" || method == "Page.frameDetached" ||
         method == "Page.navigatedWithinDocument" || method == "Page.frameRequestedNavigation" ||
         method == "Page.frameStartedNavigating" || method == "Page.frameStoppedLoading" ||
         method == "Runtime.executionContextCreated" ||
         method == "Runtime.executionContextDestroyed" ||
         method == "Runtime.executionContextsCleared" || method == "Target.attachedToTarget" ||
         method == "Target.detachedFromTarget" || method == "Target.targetDestroyed" ||
         method == "Target.targetInfoChanged" || method == "Inspector.workerScriptLoaded" ||
         method == "Inspector.targetCrashed" || method == "Runtime.consoleAPICalled" ||
         method == "Runtime.bindingCalled" || method == "Runtime.exceptionThrown" ||
         method == "Log.entryAdded" || method == "Page.lifecycleEvent" ||
         method == "Input.dragIntercepted" || method == "Page.fileChooserOpened" ||
         method == "WebAuthn.credentialAdded" || method == "WebAuthn.credentialAsserted" ||
         method == "Network.requestWillBeSent" || method == "Network.responseReceived" ||
         method == "Network.dataReceived" || method == "Network.loadingFinished" ||
         method == "Network.loadingFailed" || method == "Network.requestWillBeSentExtraInfo" ||
         method == "Network.responseReceivedExtraInfo" || method == "Fetch.requestPaused";
}

// The events that decide which session speaks for a frame.
static bool FrameReport(const std::string& method) {
  return method == "Target.attachedToTarget" || method == "Target.detachedFromTarget" ||
         method == "Page.frameAttached" || method == "Page.frameNavigated" ||
         method == "Page.frameDetached" || method.starts_with("Runtime.executionContext") ||
         method == "Inspector.targetCrashed";
}

auto Source::LogFrameOwners() const -> void {
  if (!std::getenv("SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS")) return;
  auto rows = CefListValue::Create();
  for (const auto& [id, frame] : frame_states_) {
    auto row = CefListValue::Create();
    for (const auto& value : {id, frame.parent, frame.session, frame.context_identity,
                              frame.utility_identity, std::string(frame.crashed ? "crashed" : "")})
      row->SetString(row->GetSize(), value);
    rows->SetList(rows->GetSize(), row);
  }
  auto value = CefValue::Create();
  value->SetList(rows);
  std::fprintf(stderr, "native owners %s\n",
               CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString().c_str());
}

auto Source::ToolEvent(const std::string& reported, Dict data, const std::string& session) -> void {
  struct Owners {
    const Source& source;
    bool changed;
    ~Owners() {
      if (changed) source.LogFrameOwners();
    }
  } owners{*this, FrameReport(reported)};
  if (reported == "Emulation.virtualTimeBudgetExpired") {
    if (session.empty() && native_virtual_time_) native_virtual_time_->BudgetExpired(Now());
    return;
  }
  if (!data || !ToolEventWanted(reported)) return;
  if (std::getenv("SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS")) {
    const auto json = Json(data);
    std::fprintf(stderr, "native event %s session=%s: %.*s\n", reported.c_str(), session.c_str(),
                 static_cast<int>(std::min(json.size(), size_t(8192))), json.data());
  }
  // An iframe's process died: its contexts are gone as if they were cleared, but its session
  // stays open. The page's own process and workers have paths of their own.
  const bool crashed = reported == "Inspector.targetCrashed";
  if (crashed && !sessions_.contains(session)) return;
  if (crashed && network_) network_->SessionCrashed(session);
  const std::string method = crashed ? "Runtime.executionContextsCleared" : reported;
  // Passive diagnostics only: never route chunk observations through request
  // migration, archive publication, native cursors or SDK event consumers.
  if (method == "Network.dataReceived") return;
  if (NativeFrameDebuggerRegistrationEvent(method)) return;
  if (NativeVirtualTimeTargetEvent(method, data, session)) return;
  if (data && method == "Page.frameStartedNavigating")
    NativePristineNavigationStarted(session, data->GetString("frameId").ToString());
  if (data && InitSnapshotTraffic(method, data, session)) return;
  if (!data) return;
  if (native_coverage_ && session.empty() && method == "Page.frameNavigated") {
    NativeCoverageScripts();
    auto frame = data->GetDictionary("frame");
    if (frame && !frame->HasKey("parentId")) native_coverage_->Navigated();
  }
  if (CredentialEvent(method, data, session)) return;
  if (element_states_ && method == "Runtime.executionContextDestroyed" &&
      data->GetInt("executionContextId") > 0)
    element_states_->ContextDestroyed(session, data->GetInt("executionContextId"));
  if (element_states_ && method == "Runtime.executionContextsCleared")
    element_states_->ContextDestroyed(session);
  // Retire exact renderer object ownership before worker-only context events
  // return early; physical private commands remain pinned until their ACK.
  if (page_errors_ && method == "Runtime.executionContextDestroyed" &&
      data->GetInt("executionContextId") > 0)
    page_errors_->ContextDestroyed(session, data->GetInt("executionContextId"));
  if (page_errors_ && method == "Runtime.executionContextsCleared")
    page_errors_->ContextDestroyed(session);
  NativeWorkerDebuggerRuntime(method, data, session);
  NativeDeveloperWorkersChanged();
  WorkerConsoleRuntimeEvent(method, data, session);
  if (WorkerRuntimeEvent(method, data, session)) return;
  WorkerAttributeNetwork(method, data, session);
  if (method == "Network.requestWillBeSent") AttributeInitialPopupRequest(data);
  if (method == "Target.targetDestroyed") {
    if (network_) network_->WorkerDestroyed(data->GetString("targetId").ToString());
    NativeWorkerTargetDestroyed(data);
    return;
  }
  if (method == "Target.targetInfoChanged") {
    WorkerUpdated(data);
    return;
  }
  InitialNavigationEvent(method, data, session);
  if (ActionNavigationEvent(method, data)) return;
  if (method == "Runtime.exceptionThrown") {
    NativeVirtualTimeException(data, session);
    ConsoleException(data, session);
    return;
  }
  if (method == "Runtime.bindingCalled") {
    if (bindings_) bindings_->Event(data, session);
    return;
  }
  if (network_ && (method.starts_with("Network.") || method == "Fetch.requestPaused"))
    network_->Event(method, data, session);
  if (method == "Network.requestWillBeSent" || method == "Network.loadingFinished" ||
      method == "Network.loadingFailed") {
    if (session.empty() && private_response_) private_response_->Primary(method, data);
    NativeImageStreamEvent(method, data, session);
  }
  if (method == "Fetch.requestPaused") return;
  if (method == "Page.fileChooserOpened") {
    FileChooserEvent(data, session);
    return;
  }
  if (method == "Input.dragIntercepted") {
    NativeDragEvent(data);
    return;
  }
  if (method == "Page.lifecycleEvent") {
    const auto id = data->GetString("frameId").ToString();
    const auto frame = frame_states_.find(id);
    if (frame != frame_states_.end()) {
      const auto loader = data->GetString("loaderId").ToString();
      if (data->GetString("name") == "init") FrameDocument(frame->second, loader, session);
      if (loader == frame->second.loader)
        frame->second.milestones.insert(data->GetString("name").ToString());
      if (ready_ && session.empty() && id == main_frame_id_ && loader == frame->second.loader) {
        const auto timestamp = suitecut::DictionaryNumber(data, "timestamp") * 1000;
        if (!engine_.network_archive().PageLifecycle(
                network_context_id_, "page:" + std::to_string(page_id_), data->GetString("name"),
                timestamp,
                std::chrono::duration<double, std::milli>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count(),
                loader))
          NetworkFatal("Native HAR actual page lifecycle metadata rejected");
      }
    }
    CheckNavigations();
    return;
  } else if (method.starts_with("Network.")) {
    if (method == "Network.requestWillBeSent" || method == "Network.responseReceived" ||
        method == "Network.loadingFinished" || method == "Network.loadingFailed")
      NetworkEvent(method, data, session);
    return;
  } else if (method == "Runtime.consoleAPICalled") {
    const auto worker = worker_sessions_.find(session);
    if (worker != worker_sessions_.end() && worker_targets_.at(worker->second).kind != "worker") {
      auto args = data->GetList("args");
      if (args)
        for (size_t i = 0; i < args->GetSize(); ++i) {
          auto value = args->GetDictionary(i);
          if (value && value->GetType("objectId") == VTYPE_STRING) {
            auto release = CefDictionaryValue::Create();
            release->SetString("objectId", value->GetString("objectId"));
            SendDevTools("Runtime.releaseObject", release, session);
          }
        }
      return;
    }
    auto args = data->GetList("args");
    std::string text;
    if (args)
      for (std::size_t index = 0; index < args->GetSize(); ++index) {
        if (index) text += " ";
        text += ConsolePreview(args->GetDictionary(index));
      }
    auto stack = data->GetDictionary("stackTrace");
    auto calls = stack ? stack->GetList("callFrames") : nullptr;
    auto location = calls && calls->GetSize() ? calls->GetDictionary(0) : nullptr;
    ConsoleEvent(data->GetString("type"), text, location, Number(data, "timestamp"), args, session,
                 data->GetInt("executionContextId"));
    return;
  } else if (method == "Log.entryAdded") {
    auto entry = data->GetDictionary("entry");
    if (entry && entry->GetString("source") == "worker" &&
        worker_targets_.contains(entry->GetString("workerId")))
      return;
    if (entry) {
      auto location = CefDictionaryValue::Create();
      location->SetString("url", entry->GetString("url"));
      location->SetInt("lineNumber", entry->GetInt("lineNumber"));
      ConsoleEvent(entry->GetString("level").ToString(), entry->GetString("text").ToString(),
                   location, Number(entry, "timestamp"));
    }
    return;
  } else if (method == "Target.attachedToTarget") {
    auto info = data->GetDictionary("targetInfo");
    const auto child = data->GetString("sessionId").ToString();
    if (!info || child.empty()) {
      FailChildBootstrap("Invalid native child target identity");
      return;
    }
    const auto worker_generation = worker_generation_;
    if (WorkerAttached(data, session)) {
      NativeWorkerReattached(data, worker_generation);
      NativeWorkerDebuggerAttached(data, worker_generation);
      return;
    }
    if (info->GetString("type") != "iframe") {
      DeferChildBootstrap(child, "", true);
      return;
    }
    const auto frame_id = info->GetString("targetId").ToString();
    if (frame_id.empty()) {
      FailChildBootstrap("Invalid native child frame identity");
      return;
    }
    if (child == session ||
        (native_target_parents_.contains(child) && native_target_parents_.at(child) != session)) {
      FailChildBootstrap("Invalid native child target parent identity");
      return;
    }
    if (network_) network_->FrameSessionAttached(child, frame_id);
    if (!NativeFrameDebuggerAttached(child, session, frame_id)) return;
    // Only observed live Inspector edges belong here.
    native_target_parents_[child] = session;
    if (const auto known = frame_states_.find(frame_id); known != frame_states_.end())
      NativeFrameDebuggerFrameInvalidated(frame_id, known->second.session);
    if (auto* frame = ownership_.SessionOpened(child, frame_id, session,
                                               info->GetString("parentFrameId").ToString()))
      FrameContextChanged(*frame);
    native_pristine_child_waiting_[child] =
        data->GetType("waitingForDebugger") == VTYPE_BOOL && data->GetBool("waitingForDebugger");
    DeferChildBootstrap(child, frame_id, false);
    return;
  } else if (method == "Target.detachedFromTarget") {
    const auto detached = data->GetString("sessionId").ToString();
    // Chromium drops the commands a session still had when it goes, so their
    // replies never come to retire these.
    std::erase_if(raw_replies_, [&](const auto& reply) { return reply.second == detached; });
    NativeTargetSessionDetached(detached);
    return;
  } else if (method == "Page.frameAttached") {
    auto info = CefDictionaryValue::Create();
    info->SetString("id", data->GetString("frameId"));
    info->SetString("parentId", data->GetString("parentFrameId"));
    StoreFrame(info, "frameattached", session);
  } else if (method == "Page.frameNavigated") {
    auto frame = data->GetDictionary("frame");
    if (frame) {
      const bool restored = data->GetString("type") == "BackForwardCacheRestore";
      if (StoreFrame(frame, "framenavigated", session, restored))
        NativePristineCommitted(session, frame->GetString("id").ToString(), restored);
    }
  } else if (method == "Page.navigatedWithinDocument") {
    if (data->GetString("frameId") == main_frame_id_) {
      initial_history_dirty_ = true;
      initial_history_candidate_ = false;
    }
    const auto found = frame_states_.find(data->GetString("frameId"));
    // The session a frame left can still report on the document it had there.
    if (found != frame_states_.end() && found->second.session == session) {
      const auto url = data->GetString("url").ToString();
      found->second.url = url;
      ++found->second.navigation;
      FrameEvent("framenavigated", found->second);
      CheckNavigations();
      if (found->first == main_frame_id_) {
        if (navigation_) Complete(navigation_, true);
        auto response = CefDictionaryValue::Create();
        response->SetString("url", url);
        response->SetInt("status", 0);
        const auto waiters = navigation_waiters_;
        for (const int id : waiters) Complete(id, true, "", Json(response));
      }
    }
  } else if (method == "Page.frameDetached") {
    const auto id = data->GetString("frameId").ToString();
    if (data->GetString("reason") == "swap") {
      const auto known = frame_states_.find(id);
      if (known != frame_states_.end() && known->second.session == session) {
        NativeFrameDebuggerFrameInvalidated(id, session);
        CompleteVisibilityInFrame(id);
      }
      if (auto* frame = ownership_.Swapped(id, session)) FrameContextChanged(*frame);
      if (network_) network_->FrameLeft(id, session);
      // The document the session had there takes its frames with it.
      for (const auto& child : ownership_.Children(id, session)) DetachFrame(child);
    } else
      DetachFrame(id, true);
  } else if (method == "Runtime.executionContextCreated") {
    FrameContextCreated(data, session);
  } else if (method == "Runtime.executionContextDestroyed") {
    const int context = data->GetInt("executionContextId");
    const auto destroyed_identity = data->GetString("executionContextUniqueId").ToString();
    NativePristineContextDestroyed(session, context, destroyed_identity);
    if (bindings_ && context > 0) bindings_->ContextRemoved(session, context);
    if (context > 0) CompleteCountsInContext(session, context, destroyed_identity);
    ownership_.ContextDestroyed(session, context, destroyed_identity,
                                [&](FrameState& frame, bool main) {
                                  if (main) NativeFrameDebuggerFrameInvalidated(frame.id, session);
                                  FrameContextChanged(frame);
                                });
  } else {
    NativeFrameDebuggerContextsCleared(session);
    NativePristineContextsCleared(session);
    CompleteCountsInContext(session);
    if (bindings_) bindings_->ContextRemoved(session);
    ownership_.ContextsCleared(session, [this](FrameState& frame) { FrameContextChanged(frame); });
    if (crashed) {
      ownership_.Crashed(session);
      for (const auto& held : ownership_.Held(session)) DetachFrame(held);
    }
  }
}

auto Source::FrameContextCreated(Dict data, const std::string& session) -> void {
  auto context = data->GetDictionary("context");
  auto aux = context ? context->GetDictionary("auxData") : nullptr;
  if (!aux || !(aux->GetBool("isDefault") || context->GetString("name") == "__suitecut_dom__"))
    return;
  const auto id = aux->GetString("frameId").ToString();
  if (id.empty()) return;
  const auto identity = context->GetString("uniqueId").ToString();
  if (identity.empty()) {
    Error("Native execution context unique identity unavailable");
    return;
  }
  const bool main = aux->GetBool("isDefault");
  auto* frame = ownership_.ContextCreated(
      {id, main, context->GetInt("id"), identity, context->GetString("origin").ToString()},
      session);
  if (!frame) return;
  FrameContextChanged(*frame);
  if (main) MainContextInUse(*frame);
  CheckNavigations();
}

// Also for a context the frame had before: one whose session speaks for the frame again.
auto Source::MainContextInUse(FrameState& frame) -> void {
  NativeFrameDebuggerDefaultObserved(frame);
  NativePristineContextCreated(frame.id);
  if (frame.id == main_frame_id_ && settings_bootstrap_) SettingsCommit();
  if (dom_worlds_) EnsureUtilityWorld(frame.id);
  if (bindings_ && !bindings_->HasContext(frame.session, frame.context))
    bindings_->ContextAvailable(FrameJson(frame), frame.session, frame.context);
}

}  // namespace suitecut::browser
