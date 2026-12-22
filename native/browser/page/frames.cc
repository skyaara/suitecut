// SPDX-License-Identifier: MIT
#include "page/source.h"

namespace suitecut::browser {
auto Source::FrameContextChanged(FrameState& frame) -> void {
  NativeHighlightsFrameChanged(frame.id);
  if (snapshot_references_) {
    snapshot_references_->InvalidateFrame(frame.id, Now());
    WakeDeadlines();
  }
  if (frame.context_generation == std::numeric_limits<uint64_t>::max()) {
    Error("Native execution context generation exhausted");
    return;
  }
  ++frame.context_generation;
}

auto Source::FrameJson(const FrameState& frame) -> Dict {
  auto info = CefDictionaryValue::Create();
  info->SetString("id", frame.id);
  info->SetString("parentId", frame.parent);
  suitecut::InboundSetString(info, "name", frame.name);
  info->SetString("url", frame.url);
  info->SetDouble("navigationSequence", static_cast<double>(frame.navigation));
  return info;
}

auto Source::JournalEvent(uint64_t sequence, const std::string& event, const std::string& json)
    -> void {
  // waitForEvent predicates read this journal from their cursor. Nothing is
  // evicted; the journal is released with its page.
  event_history_.push_back({sequence, event, json});
  event_history_bytes_ += json.size();
  PumpEventPredicates();
}

auto Source::FrameEvent(const char* event, const FrameState& frame) -> void {
  if (settings_bootstrap_) return;
  if (std::string(event) == "framenavigated" && frame.id == main_frame_id_) ConsoleNavigation();
  if (!ready_) return;
  const auto sequence = ++event_sequence_;
  auto header = Header("event");
  header->SetString("event", event);
  header->SetDictionary("frame", FrameJson(frame));
  header->SetDouble("sequence", static_cast<double>(sequence));
  JournalEvent(sequence, event, Json(FrameJson(frame)));
  SendPacket(header);
  std::vector<int> waiters;
  for (const auto& [id, name] : event_waiters_)
    if (name == event) waiters.push_back(id);
  for (const int id : waiters) Complete(id, true, "", Json(FrameJson(frame)));
}

auto Source::StoreFrame(Dict info, const char* event, const std::string& session, bool restored)
    -> bool {
  const auto id = info->GetString("id").ToString();
  std::string name;
  if (!suitecut::ReadInspectorFrameName(info, name)) {
    Error("Native frame name metadata encoding is invalid");
    return false;
  }
  // Chromium reports a committed frame's fragment separately from its URL.
  const auto url = info->GetString("url").ToString() + info->GetString("urlFragment").ToString();
  if (id.empty()) {
    Degraded("Native frame metadata has no frame id");
    return false;
  }
  using Report = decltype(ownership_)::Report;
  const bool navigated = std::strcmp(event, "framenavigated") == 0;
  const auto known = frame_states_.find(id);
  const bool had_context = known != frame_states_.end() && known->second.context;
  auto* reported = ownership_.Reported(navigated ? restored ? Report::Restored : Report::Navigated
                                       : *event  ? Report::Attached
                                                 : Report::Tree,
                                       id, info->GetString("parentId").ToString(), session);
  if (reported && navigated) {
    NativeFrameDebuggerFrameInvalidated(id, session);
    CompleteCountsInFrame(id);
    if (bindings_ && !restored) bindings_->FrameRemoved(id);
  }
  // The document the session had there takes its frames with it. Chromium can discard them
  // without a frameDetached event for each.
  if (navigated)
    for (const auto& child : ownership_.Children(id, session)) DetachFrame(child);
  if (!reported) return false;
  auto& frame = *reported;
  frame.name = name;
  frame.url = url;
  engine_.contexts()->PageOriginObserved(page_id_, frame.url);
  if (info->GetType("securityOrigin") == VTYPE_STRING)
    frame.origin = info->GetString("securityOrigin").ToString();
  const auto loader = info->GetString("loaderId").ToString();
  if (!loader.empty()) FrameDocument(frame, loader);
  if (navigated) {
    FrameContextChanged(frame);
    frame.milestones.insert("commit");
    ++frame.navigation;
    InvalidateFrameHandles(id);
    upload_store_.DropFrame(id);
  }
  if (frame.parent.empty() && session.empty()) {
    main_frame_id_ = id;
    NativeFrameDebuggerMainObserved();
  }
  if (restored && frame.context > 0 && !frame.context_identity.empty())
    NativeFrameDebuggerDefaultObserved(frame);
  if (!*event && id == main_frame_id_ && frame.url == last_cef_load_url_) {
    frame.milestones.insert("commit");
    frame.milestones.insert("DOMContentLoaded");
    frame.milestones.insert("load");
  }
  // Its context was reported before the frame was, or is that of the empty document before it.
  if (frame.context && (!had_context || (navigated && !restored))) MainContextInUse(frame);
  if (dom_worlds_) EnsureUtilityWorld(id);
  if (*event) FrameEvent(event, frame);
  if (restored) {
    if (bindings_ && frame.context)
      bindings_->ContextAvailable(FrameJson(frame), session, frame.context);
    ObserveRestoredDocument(id);
  }
  CheckNavigations();
  if (!ready_ && id == main_frame_id_ && PopupDocumentCommitted()) MaybeReady();
  // Chromium does not report the frames in a restored page again.
  if (restored) RequestFrameTree(session);
  for (const auto& child : ownership_.Unreported()) RequestFrameTree(child);
  return true;
}

auto Source::RequestFrameTree(const std::string& session) -> void {
  const int id = AllocateDevToolsId();
  if (!id) return;
  session_trees_[id] = session;
  if (!SubmitDevTools(id, "Page.getFrameTree", nullptr, session)) session_trees_.erase(id);
}

auto Source::ImportFrameTree(Dict tree, const std::string& session, int observed_tree) -> void {
  auto info = tree->GetDictionary("frame");
  if (!info) return;
  const auto id = info->GetString("id").ToString();
  const bool known = frame_states_.contains(id);
  // The reply can be older than what the engine knows by now.
  if (!StoreFrame(info, "", session)) return;
  if (ready_ && !known && id != main_frame_id_) {
    // It came back with a restored page. This is the first anyone hears of it.
    FrameEvent("frameattached", frame_states_.at(id));
    ObserveRestoredDocument(id);
  }
  NativeFrameDebuggerInitialAssociated(observed_tree, id, session);
  auto children = tree->GetList("childFrames");
  if (children)
    for (size_t i = 0; i < children->GetSize(); ++i) {
      auto child = children->GetDictionary(i);
      if (child) ImportFrameTree(child, session, observed_tree);
    }
}

// A popup's first document is the page it opened, not a blank one, so the
// popup is ready once that document commits. Waiting for its load event held
// every command on the new tab until the site's last image arrived.
auto Source::PopupDocumentCommitted() const -> bool {
  if (blank_tab_ || !engine_.contexts()->IsPopup(page_id_)) return false;
  const auto frame = frame_states_.find(main_frame_id_);
  return frame != frame_states_.end() && !frame->second.url.empty() &&
         frame->second.url != "about:blank";
}

auto Source::MaybeReady() -> void {
  if (ready_ || !native_websocket_policy_root_ready_ || !native_worker_discovery_ready_ ||
      !private_response_ready_ ||
      (private_response_ && private_response_->parent_close_requested()) || !geolocation_ready_ ||
      !initial_empty_ready_ || settings_bootstrap_ || (settings_page_ && !settings_applied_) ||
      !authentication_ready_ || !network_policy_ready_ ||
      (!initial_loaded_ && !PopupDocumentCommitted()) || main_frame_id_.empty())
    return;
  const auto frame = frame_states_.find(main_frame_id_);
  if (frame == frame_states_.end()) return;
  if (!NativeWidgetMouseReady()) return;
  if (engine_.http_user_agent_.empty()) {
    if (http_user_agent_pending_) return;
    http_user_agent_pending_ = true;
    const int id = AllocateDevToolsId();
    if (!id) {
      NetworkFatal("Native HTTP user-agent discovery command unavailable");
      return;
    }
    network_calls_.emplace(
        id, NetworkCall{"",
                        [this](bool ok, const std::string& json) {
                          if (closing_page_) return;
                          const auto value = ok ? CefParseJSON(json, JSON_PARSER_RFC) : nullptr;
                          const auto result = value ? value->GetDictionary() : nullptr;
                          const auto agent =
                              result ? result->GetString("userAgent").ToString() : "";
                          if (agent.empty()) {
                            NetworkFatal("Native browser user-agent discovery failed");
                            return;
                          }
                          engine_.http_user_agent_ = agent;
                          MaybeReady();
                        },
                        Now() + 30000});
    WakeDeadlines();
    if (!SubmitDevTools(id, "Browser.getVersion", CefDictionaryValue::Create(), "")) {
      network_calls_.erase(id);
      NetworkFatal("Native browser user-agent discovery dispatch failed");
    }
    return;
  }
  if (!PrepareInitialHistory()) return;
  if (!engine_.StartupReady(page_id_)) return;
  native_creation_handler_receipt_.reset();
  ready_ = true;
  auto header = Header("ready");
  header->SetDouble("timestampMs", Now());
  header->SetString("cefVersion", CEF_VERSION);
  header->SetInt("captureWidth", capture_width_);
  header->SetInt("captureHeight", capture_height_);
  auto viewport = CefDictionaryValue::Create();
  viewport->SetInt("width", width_);
  viewport->SetInt("height", height_);
  if (context_settings_ && context_settings_->no_fixed_viewport)
    header->SetNull("viewport");
  else
    header->SetDictionary("viewport", viewport);
  auto capabilities = suitecut::NativeBackendCapabilities();
  capabilities->SetBool("originalWidgetInputReceipts",
                        native_widget_mouse_ && native_widget_mouse_->available());
  // Only when asked for: a client that did not ask may refuse a capability it
  // does not know.
  if (HostEventsEnabled()) {
    capabilities->SetBool("hostEvents", true);
    // A failed main-frame load is a loaderror host event, and recoverPage
    // takes a url or history target.
    capabilities->SetBool("loadErrors", true);
    capabilities->SetBool("recoverTarget", true);
#if defined(__APPLE__)
    // Windowed pages shown through a remote layer (newPage layer, layerView).
    if (!ChromeWindowMode()) capabilities->SetBool("layerViews", true);
#endif
  }
  header->SetDictionary("capabilities", capabilities);
  if (const auto video = engine_.VideoMetadata(page_id_)) header->SetDictionary("video", video);
  header->SetDictionary("mainFrame", FrameJson(frame->second));
  SendPacket(header);
  FlushDownloadEvents();
  if (page_id_ == 1) StartReader();
  EmitFrame();
}

auto Source::EndRequestWithoutEvent(const std::string& key, const char* reason) -> void {
  const auto document = documents_.find(key);
  if (document == documents_.end() || document->second.finished) return;
  document->second.finished = true;
  if (document->second.error.empty()) document->second.error = reason;
}

auto Source::FrameDocument(FrameState& frame, const std::string& loader) -> void {
  if (loader == frame.loader) return;
  const auto previous = std::exchange(frame.loader, loader);
  frame.milestones.clear();
  // A request the previous document left unanswered ends with that document, and so does that
  // document's own request if it was still arriving. Chromium is not relied on to report an
  // end for either, and each would otherwise keep this frame from ever being network-idle
  // again. A navigation that has not committed stays: the browser process reports its end.
  bool ended = false;
  std::erase_if(active_requests_, [&](const auto& row) {
    const auto& request = row.second;
    if (request.frame != frame.id || request.loader.empty() || request.loader == loader ||
        (request.navigation && request.loader != previous))
      return false;
    EndRequestWithoutEvent(row.first, "Document replaced");
    ended = true;
    return true;
  });
  // A body read waiting on one of them fails now instead of at its timeout.
  if (ended) CheckBodies();
}

auto Source::DetachFrame(const std::string& root, bool for_good) -> void {
  const auto detached = ownership_.Subtree(root);
  for (const auto& frame : detached) {
    const auto known = frame_states_.find(frame);
    if (known != frame_states_.end())
      NativeFrameDebuggerFrameInvalidated(frame, known->second.session);
    NativePristineFrameDetached(frame);
  }
  if (element_states_)
    for (const auto& frame : detached) element_states_->FrameRemoved(frame);
  if (snapshot_references_) {
    for (const auto& frame : detached) snapshot_references_->InvalidateFrame(frame, Now());
    WakeDeadlines();
  }
  if (network_)
    for (const auto& frame : detached) network_->FrameRemoved(frame);
  // The requests of a detached frame end with it, with no event: a body read waiting on one
  // fails now instead of at its timeout.
  std::erase_if(active_requests_, [&](const auto& row) {
    if (!detached.contains(row.second.frame)) return false;
    EndRequestWithoutEvent(row.first, "Frame detached");
    return true;
  });
  CheckBodies();
  std::vector<int> canceled;
  for (const auto& [id, frame] : operation_frames_)
    if (detached.contains(frame)) canceled.push_back(id);
  for (const int id : canceled) {
    const auto input = input_work_.find(id);
    // A synchronous click handler may remove its own frame. Once the final
    // release has entered Chromium, retain the original operation
    // until its input ACK and renderer barrier; detachment is not that ACK.
    if (input != input_work_.end() && input->second->final_release_submitted)
      operation_frames_.erase(id);
    else if (count_queries_.contains(id))
      CompleteCountZero(id);
    else if (visibility_snapshots_.Contains(id))
      CompleteVisibilityEmpty(id);
    else if (lazy_queries_.contains(id) && !author_query_evaluations_.contains(id))
      RetryContext(id);
    else
      Complete(id, false, "Native frame detached");
  }
  for (auto it = utility_worlds_.begin(); it != utility_worlds_.end();) {
    if (detached.contains(it->second.frame))
      it = utility_worlds_.erase(it);
    else
      ++it;
  }
  DomWorldsSettled(false);
  for (const auto& id : detached) {
    if (bindings_) bindings_->FrameRemoved(id);
    InvalidateFrameHandles(id);
    upload_store_.DropFrame(id);
    const auto found = frame_states_.find(id);
    if (found != frame_states_.end()) {
      NetworkActivity(found->second.parent);
      FrameEvent("framedetached", found->second);
    }
    ownership_.Removed(id, for_good);
  }
}

auto Source::InvalidateFrameHandles(const std::string& frame) -> void {
  NativeHighlightsFrameChanged(frame);
  ConsoleFrameRemoved(frame);
  for (auto it = handles_.begin(); it != handles_.end();) {
    if (it->second.frame_id != frame) {
      ++it;
      continue;
    }
    auto params = CefDictionaryValue::Create();
    params->SetString("objectGroup", it->second.group);
    if (browser_) SendDevTools("Runtime.releaseObjectGroup", params, it->second.session);
    it = handles_.erase(it);
  }
}

auto Source::FrameId(Dict message) -> std::string {
  return message->GetType("frame") == VTYPE_STRING ? message->GetString("frame").ToString()
                                                   : main_frame_id_;
}

// A page a person browses never needs its frames' DOM worlds, and an ad-heavy
// site has dozens of frames. The first command that can use one asks for all
// of them and waits for the answers, so it finds what every later command
// finds: each frame's world in place. From then on a new document gets its
// world as soon as it has a context.
auto Source::WantDomWorlds() -> void {
  if (dom_worlds_) return;
  dom_worlds_ = true;
  std::vector<std::string> frames;
  for (const auto& [id, frame] : frame_states_) frames.push_back(id);
  for (const auto& id : frames) EnsureUtilityWorld(id);
  if (utility_worlds_.empty()) return;
  dom_worlds_settling_ = true;
  // A frame that never answers costs the waiting commands one second, once
  // (Deadlines ends the wait). They then run as they would beside any frame
  // whose world is still pending.
  dom_worlds_deadline_ = Now() + 1000;
}

// Holds a command back while the page's first DOM worlds are being created.
// Commands held together run in the order they arrived. Only commands in the
// operation registry are held: the ones Command answers before it (console
// receipts, a viewer's frame subscription, layer view and surface output, a
// locator handler's registration, action and predicate continuations, cancel)
// run on arrival, ahead of any that are held.
auto Source::DeferForDomWorlds(int id, std::function<void()> run) -> bool {
  if (!dom_worlds_settling_) return false;
  const auto operation = operations_.Get(id);
  if (!operation) return false;
  const auto origin = suitecut::CurrentNativeWorkOrigin();
  dom_world_waiters_.push_back(
      [this, id, generation = operation->generation, origin, run = std::move(run)] {
        if (!operations_.IsCurrent(id, generation) || !browser_ || closing_page_) return;
        const auto original = operations_.Get(id);
        if (original && original->deadline_ms > 0 && Now() >= original->deadline_ms) {
          Complete(id, false, "Native operation timed out");
          return;
        }
        const suitecut::NativeWorkOriginFrame scope(origin);
        run();
      });
  return true;
}

// The last answer can arrive in the middle of other work (a frame detaching, a
// refused dispatch, a deadline tick), so the held commands run from a task of
// their own. The page keeps holding until then: a command that arrives first
// and would be held still queues behind them.
auto Source::DomWorldsSettled(bool expired) -> void {
  if (!dom_worlds_settling_ || dom_worlds_release_posted_) return;
  if (!expired && !utility_worlds_.empty()) return;
  dom_worlds_release_posted_ = true;
  CefPostTask(TID_UI, new Task(
                          [self = CefRefPtr<Source>(this), expired] {
                            self->dom_worlds_release_posted_ = false;
                            if (!self->dom_worlds_settling_) return;
                            // A frame created meanwhile was asked too; its answer comes back here.
                            if (!expired && !self->utility_worlds_.empty()) return;
                            self->dom_worlds_settling_ = false;
                            auto waiters = std::exchange(self->dom_world_waiters_, {});
                            for (auto& run : waiters) run();
                          },
                          suitecut::AcceptedTaskWork::Kind::Work, suitecut::NativeWorkOrigin{}));
}

auto Source::EnsureUtilityWorld(const std::string& id) -> void {
  const auto frame = frame_states_.find(id);
  if (frame == frame_states_.end() || !frame->second.context || frame->second.utility_context)
    return;
  for (const auto& [call, world] : utility_worlds_)
    if (world.frame == id && world.session == frame->second.session &&
        world.loader == frame->second.loader)
      return;
  const int call = AllocateDevToolsId();
  if (!call) {
    Error("Native DOM execution world command unavailable");
    return;
  }
  auto params = CefDictionaryValue::Create();
  params->SetString("frameId", id);
  params->SetString("worldName", "__suitecut_dom__");
  utility_worlds_[call] = {id, frame->second.session, frame->second.loader};
  if (!SubmitDevTools(call, "Page.createIsolatedWorld", params, frame->second.session)) {
    // The next operation that needs this frame's world asks for it again.
    utility_worlds_.erase(call);
    Degraded("Native DOM execution world dispatch failed");
    DomWorldsSettled(false);
  }
}

auto Source::WithFrame(int owner, const std::string& frame, std::function<void(int)> action,
                       bool utility) -> void {
  const auto operation = operations_.Get(owner);
  if (!operation || !browser_) return;
  if (!ReferenceFrameOperationCurrent(owner)) return;
  if (element_bounds_operations_.contains(owner) &&
      operations_.IsExpired(owner, operation->generation, Now())) {
    Complete(owner, false, "boundingBox: Native operation timed out");
    return;
  }
  if (const auto bounds = element_bounds_work_.find(owner); bounds != element_bounds_work_.end())
    if (const auto work = bounds->second; work && !ElementBoundsCurrent(work)) return;
  if (locator_predicate_operations_.contains(owner) &&
      operations_.IsExpired(owner, operation->generation, Now())) {
    Complete(owner, false, "waitForFunction: Native operation timed out");
    return;
  }
  if (const auto predicate = locator_predicate_work_.find(owner);
      predicate != locator_predicate_work_.end())
    if (!LocatorPredicateCurrent(predicate->second)) return;
  if (aria_json_operations_.contains(owner) &&
      operations_.IsExpired(owner, operation->generation, Now())) {
    Complete(owner, false, "ariaSnapshotJSON: Native operation timed out");
    return;
  }
  if (const auto snapshot = aria_json_work_.find(owner); snapshot != aria_json_work_.end())
    if (!AriaJSONCurrent(snapshot->second)) return;
  const auto found = frame_states_.find(frame);
  if (found == frame_states_.end()) {
    if (count_queries_.contains(owner))
      CompleteCountZero(owner);
    else if (visibility_snapshots_.Contains(owner))
      CompleteVisibilityEmpty(owner);
    else if (lazy_queries_.contains(owner))
      RetryContext(owner);
    else
      Complete(owner, false, "Native frame detached or unavailable");
    return;
  }
  operation_frames_[owner] = frame;
  operation_sessions_[owner] = found->second.session;
  if (utility) EnsureUtilityWorld(frame);
  // Count observes the current document once; it does not wait for a new one.
  const int context = utility && (!count_queries_.contains(owner) || found->second.utility_context)
                          ? found->second.utility_context
                          : found->second.context;
  if (visibility_snapshots_.Contains(owner)) {
    const auto identity = context == found->second.utility_context ? found->second.utility_identity
                                                                   : found->second.context_identity;
    if (!visibility_snapshots_.Bind(owner, operation->generation, frame, found->second.session,
                                    found->second.loader, context, identity)) {
      Complete(owner, false, "Native visibility snapshot scope unavailable");
      return;
    }
    // A live document can be waiting for its utility world to initialize.
    // Absence of that utility world alone is not proof of an empty document.
    if (!context && !found->second.context) {
      CompleteVisibilityEmpty(owner);
      return;
    }
  }
  if (context > 0) {
    if (count_queries_.contains(owner)) count_contexts_[owner] = {found->second.session, context};
    action(context);
    return;
  }
  if (count_queries_.contains(owner)) {
    CompleteCountZero(owner);
    return;
  }
  CefPostDelayedTask(
      TID_UI,
      new Task([self = CefRefPtr<Source>(this), owner, generation = operation->generation, frame,
                action = std::move(action), utility] {
        if (self->operations_.IsCurrent(owner, generation))
          self->WithFrame(owner, frame, action, utility);
      }),
      10);
}

auto Source::ResolveFramePath(int id, uint64_t generation, Dict message, size_t index,
                              const std::string& frame, std::function<void(Dict)> done,
                              std::function<void()> unavailable) -> void {
  if (!operations_.IsCurrent(id, generation)) return;
  auto path = message->GetList("framePath");
  if (!path || index == path->GetSize()) {
    auto resolved = message->Copy(false);
    resolved->SetString("frame", frame);
    resolved->Remove("framePath");
    done(resolved);
    return;
  }
  if (path->GetType(index) != VTYPE_LIST) {
    Complete(id, false, "Invalid native frame locator path");
    return;
  }
  auto stage = CefDictionaryValue::Create();
  stage->SetList("query", message->GetList("framePath")->GetList(index)->Copy());
  const bool utility = !QueryNeedsMainWorld(stage);
  WithFrame(
      id, frame,
      [this, id, generation, message, index, frame, stage, done = std::move(done),
       unavailable](int context) {
        auto params = CefDictionaryValue::Create();
        params->SetInt("contextId", context);
        params->SetString("expression",
                          "(()=>{const nodes=" + QueryExpression(stage) +
                              ";if(!nodes.length)return null;if(nodes.length>1)throw new "
                              "Error('Strict frame locator matched multiple "
                              "elements');if(!['iframe','frame'].includes(nodes[0].localName))"
                              "throw new Error('Frame locator resolved to an element that is not "
                              "an iframe');return nodes[0];})()");
        params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
        evaluation_groups_[id].insert(operation_sessions_[id]);
        auto callback = [this, id, generation, message, index, frame, done, unavailable](
                            bool, const std::string& json) {
          auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
          auto result = parsed ? parsed->GetDictionary() : nullptr;
          auto node = result ? result->GetDictionary("result") : nullptr;
          if (!node || result->HasKey("exceptionDetails")) {
            Complete(id, false, "Native frame locator resolution failed");
            return;
          }
          if (node->GetString("subtype") == "null") {
            if (unavailable) {
              unavailable();
              return;
            }
            if (count_queries_.contains(id)) {
              CompleteCountZero(id);
              return;
            }
            if (visibility_snapshots_.Contains(id)) {
              CompleteVisibilityEmpty(id);
              return;
            }
            CefPostDelayedTask(TID_UI,
                               new Task([self = CefRefPtr<Source>(this), id, generation, message,
                                         index, frame, done, unavailable] {
                                 self->ResolveFramePath(id, generation, message, index, frame, done,
                                                        unavailable);
                               }),
                               20);
            return;
          }
          if (node->GetType("objectId") != VTYPE_STRING) {
            Complete(id, false, "Native iframe owner unavailable");
            return;
          }
          auto params = CefDictionaryValue::Create();
          params->SetString("objectId", node->GetString("objectId"));
          DevTools(id, "DOM.describeNode", params,
                   [this, id, generation, message, index, frame, done, unavailable](
                       bool, const std::string& json) {
                     auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                     auto result = parsed ? parsed->GetDictionary() : nullptr;
                     auto node = result ? result->GetDictionary("node") : nullptr;
                     const auto child = node ? node->GetString("frameId").ToString() : "";
                     if (child.empty() || !frame_states_.contains(child)) {
                       if (unavailable) {
                         unavailable();
                         return;
                       }
                       if (count_queries_.contains(id)) {
                         CompleteCountZero(id);
                         return;
                       }
                       if (visibility_snapshots_.Contains(id)) {
                         CompleteVisibilityEmpty(id);
                         return;
                       }
                       CefPostDelayedTask(TID_UI,
                                          new Task([self = CefRefPtr<Source>(this), id, generation,
                                                    message, index, frame, done, unavailable] {
                                            self->ResolveFramePath(id, generation, message, index,
                                                                   frame, done, unavailable);
                                          }),
                                          20);
                       return;
                     }
                     ResolveFramePath(id, generation, message, index + 1, child, done, unavailable);
                   });
        };
        if (QueryUsesMultipleWorlds(stage)) {
          auto config = stage->Copy(false);
          config->SetString("frame", frame);
          QueryInspect(id, config,
                       "if(!nodes.length)return null;if(nodes.length>1)throw new Error('Strict "
                       "frame locator matched multiple "
                       "elements');if(!['iframe','frame'].includes(nodes[0].localName))throw new "
                       "Error('Frame locator resolved to an element that is not an iframe');return "
                       "nodes[0];",
                       true, false, std::move(callback));
        } else
          DevTools(id, "Runtime.evaluate", params, std::move(callback), std::nullopt, false, true);
      },
      utility);
}

auto Source::MapFramePoint(int id, const std::string& frame, double x, double y, double width,
                           double height, std::function<void(double, double)> done) -> void {
  if (!operations_.Contains(id)) return;
  const auto current = frame_states_.find(frame);
  if (current == frame_states_.end()) {
    Complete(id, false, "Native frame detached");
    return;
  }
  if (current->second.parent.empty()) {
    done(x, y);
    return;
  }
  const auto parent = frame_states_.find(current->second.parent);
  if (parent == frame_states_.end() || width <= 0 || height <= 0) {
    Complete(id, false, "Native frame geometry unavailable");
    return;
  }
  const auto parent_session = parent->second.session;
  const auto opened = sessions_.find(parent_session);
  if (!parent_session.empty() && opened == sessions_.end()) {
    Complete(id, false, "Native frame geometry unavailable");
    return;
  }
  const auto root = parent_session.empty() ? main_frame_id_ : opened->second;
  operation_sessions_[id] = parent_session;
  auto params = CefDictionaryValue::Create();
  params->SetString("frameId", frame);
  DevTools(
      id, "DOM.getFrameOwner", params,
      [this, id, root, x, y, width, height, done](bool, const std::string& json) {
        auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
        auto result = parsed ? parsed->GetDictionary() : nullptr;
        if (!result || result->GetType("backendNodeId") != VTYPE_INT) {
          Complete(id, false, "Native frame owner geometry unavailable");
          return;
        }
        auto params = CefDictionaryValue::Create();
        params->SetInt("backendNodeId", result->GetInt("backendNodeId"));
        DevTools(
            id, "DOM.getBoxModel", params,
            [this, id, root, x, y, width, height, done](bool, const std::string& json) {
              auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
              auto result = parsed ? parsed->GetDictionary() : nullptr;
              auto model = result ? result->GetDictionary("model") : nullptr;
              auto quad = model ? model->GetList("content") : nullptr;
              if (!quad || quad->GetSize() != 8) {
                Complete(id, false, "Native frame content quad unavailable");
                return;
              }
              double q[8];
              for (size_t index = 0; index < 8; ++index)
                q[index] = quad->GetType(index) == VTYPE_INT ? quad->GetInt(index)
                                                             : quad->GetDouble(index);
              const double dx1 = q[2] - q[4], dx2 = q[6] - q[4], dx3 = q[0] - q[2] + q[4] - q[6];
              const double dy1 = q[3] - q[5], dy2 = q[7] - q[5], dy3 = q[1] - q[3] + q[5] - q[7];
              const double determinant = dx1 * dy2 - dx2 * dy1;
              double g = 0, h = 0;
              if (std::abs(dx3) > 1e-9 || std::abs(dy3) > 1e-9) {
                if (std::abs(determinant) < 1e-12) {
                  Complete(id, false, "Native frame transform is degenerate");
                  return;
                }
                g = (dx3 * dy2 - dx2 * dy3) / determinant;
                h = (dx1 * dy3 - dx3 * dy1) / determinant;
              }
              const double u = x / width, v = y / height, divisor = g * u + h * v + 1;
              if (std::abs(divisor) < 1e-12) {
                Complete(id, false, "Native frame transform is degenerate");
                return;
              }
              const double mapped_x =
                  ((q[2] - q[0] + g * q[2]) * u + (q[6] - q[0] + h * q[6]) * v + q[0]) / divisor;
              const double mapped_y =
                  ((q[3] - q[1] + g * q[3]) * u + (q[7] - q[1] + h * q[7]) * v + q[1]) / divisor;
              if (root == main_frame_id_) {
                done(mapped_x, mapped_y);
                return;
              }
              Evaluate(
                  id, "({width:innerWidth,height:innerHeight})",
                  [this, id, root, mapped_x, mapped_y, done](bool, const std::string& json) {
                    auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                    auto result = parsed ? parsed->GetDictionary() : nullptr;
                    auto remote = result ? result->GetDictionary("result") : nullptr;
                    auto viewport = remote ? remote->GetDictionary("value") : nullptr;
                    if (!viewport) {
                      Complete(id, false, "Native parent viewport unavailable");
                      return;
                    }
                    MapFramePoint(id, root, mapped_x, mapped_y, Number(viewport, "width"),
                                  Number(viewport, "height"), done);
                  },
                  root, true);
            });
      });
}

}  // namespace suitecut::browser
