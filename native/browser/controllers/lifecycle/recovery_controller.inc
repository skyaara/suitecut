// SPDX-License-Identifier: MIT
// A new epoch is admitted only by real renderer, document and Runtime facts.
uint64_t renderer_views_ = 0, failed_renderer_views_ = 0, recovery_after_renderer_ = 0,
         recovery_after_navigation_ = 0;
// |recovery_stopped_|: the load the recovery waits for was stopped, though its document may have
// committed just before that.
bool recovery_requested_ = false, recovery_stopped_ = false;
std::set<int> failed_epoch_handles_, failed_epoch_pending_handles_, failed_epoch_evaluation_groups_;
void RememberFailedEpoch() {
  failed_epoch_handles_.clear();
  failed_epoch_pending_handles_.clear();
  failed_epoch_evaluation_groups_.clear();
  for (const auto& [id, value] : handles_) failed_epoch_handles_.insert(id);
  for (const auto& [id, value] : pending_handle_groups_) failed_epoch_pending_handles_.insert(id);
  for (const auto& [id, value] : evaluation_groups_) failed_epoch_evaluation_groups_.insert(id);
}
template <class Entries>
static size_t RetiredEpochMetadata(const std::set<int>& old, const Entries& current) {
  return static_cast<size_t>(
      std::count_if(old.begin(), old.end(), [&](const int id) { return !current.contains(id); }));
}
void RendererRecoveryDiagnostics(Dict response) {
  response->SetBool("rendererFailed", renderer_failed_);
  response->SetBool("rendererRecoveryPending", recovery_requested_);
  response->SetDouble("rendererGeneration", static_cast<double>(renderer_views_));
  // These count exact retired metadata entries, not remote release ACKs.
  response->SetInt("failedEpochHandleMetadata", static_cast<int>(failed_epoch_handles_.size()));
  response->SetInt("failedEpochRetiredHandleMetadata",
                   static_cast<int>(RetiredEpochMetadata(failed_epoch_handles_, handles_)));
  response->SetInt("failedEpochPendingHandleMetadata",
                   static_cast<int>(failed_epoch_pending_handles_.size()));
  response->SetInt("failedEpochRetiredPendingHandleMetadata",
                   static_cast<int>(RetiredEpochMetadata(failed_epoch_pending_handles_,
                                                         pending_handle_groups_)));
  response->SetInt("failedEpochEvaluationGroups",
                   static_cast<int>(failed_epoch_evaluation_groups_.size()));
  response->SetInt(
      "failedEpochRetiredEvaluationGroups",
      static_cast<int>(RetiredEpochMetadata(failed_epoch_evaluation_groups_, evaluation_groups_)));
}
void CheckRendererRecovery() {
  if (!recovery_requested_ || !renderer_failed_ || !browser_ || closing_page_ ||
      renderer_views_ <= recovery_after_renderer_)
    return;
  const auto frame = frame_states_.find(main_frame_id_);
  if (frame == frame_states_.end() || frame->second.navigation <= recovery_after_navigation_ ||
      !frame->second.milestones.contains("commit") || !frame->second.context ||
      !frame->second.utility_context)
    return;
  // The native reload remains physically owned even if its observer timed out.
  recovery_requested_ = recovery_stopped_ = false;
  renderer_failed_ = false;
#if defined(OS_LINUX) || defined(__APPLE__)
  engine_.streaming()->RecoverPage(page_id_);
#endif
  auto header = Header("pagerecovered");
  header->SetDouble("rendererGeneration", static_cast<double>(renderer_views_));
  header->SetDictionary("mainFrame", FrameJson(frame->second));
  SendPacket(header);
  WokenDocument(frame->second.url, frame->second.loader);
  RestoreScroll();
}
// Ends the load a recovery waits for, and every wait for it. The page stays as its renderer left
// it, for the next recovery.
void StopRendererRecovery() {
  if (!recovery_requested_) return;
  recovery_stopped_ = true;
  browser_->StopLoad();
  std::vector<int> waiting;
  for (const auto& [id, nav] : navigations_)
    if (nav.recovery) waiting.push_back(id);
  for (const int id : waiting) Complete(id, false, "Native renderer recovery was stopped");
}
void BeginRendererRecovery(int id, Dict message, int timeout) {
  const auto operation = operations_.Get(id);
  if (!operation) return;
  if (operations_.IsExpired(id, operation->generation, Now())) {
    Complete(id, false, "Native renderer recovery original action deadline exceeded");
    return;
  }
  // The default page recovers like any other: its crash no longer ends the browser.
  if (!renderer_failed_ || !browser_ || closing_page_) {
    Complete(id, false, "Native renderer recovery requires a failed, open page");
    return;
  }
  if (FrameId(message) != main_frame_id_) {
    Complete(id, false, "Native renderer recovery requires the main frame");
    return;
  }
  const auto frame = frame_states_.find(main_frame_id_);
  if (frame == frame_states_.end()) {
    Complete(id, false, "Recovery main frame is unavailable");
    return;
  }
  const auto wait = message->GetType("waitUntil") == VTYPE_STRING
                        ? message->GetString("waitUntil").ToString()
                        : "load";
  if (wait != "commit" && wait != "domcontentloaded" && wait != "load" && wait != "networkidle") {
    Complete(id, false, "Invalid native recovery load state");
    return;
  }
  // Where the recovery goes: by default the page that crashed, reloaded. A
  // host leaving the page names its target instead, so a page that crashes
  // its renderer as it loads is never loaded again on the way out.
  if ((message->HasKey("url") &&
       (message->GetType("url") != VTYPE_STRING || message->GetString("url").empty())) ||
      (message->HasKey("history") &&
       (message->GetType("history") != VTYPE_STRING ||
        (message->GetString("history").ToString() != "back" &&
         message->GetString("history").ToString() != "forward"))) ||
      (message->HasKey("url") && message->HasKey("history"))) {
    Complete(id, false, "Invalid native recovery target");
    return;
  }
  const auto target_url = message->HasKey("url") ? message->GetString("url").ToString() : "";
  const auto history = message->HasKey("history") ? message->GetString("history").ToString() : "";
  if (!target_url.empty()) {
    // The same URLs navigateFrame takes.
    CefURLParts parts;
    const auto scheme = target_url.find('\0') == std::string::npos && CefParseURL(target_url, parts)
                            ? CefString(&parts.scheme).ToString()
                            : "";
    if (scheme != "http" && scheme != "https" && scheme != "about" && scheme != "data" &&
        scheme != "file") {
      Complete(id, false, "Invalid native recovery URL");
      return;
    }
  }
  // With no entry that way, the recovery is a reload, as a history command
  // with nowhere to go leaves a live page where it is.
  const bool back = history == "back" && browser_->CanGoBack();
  const bool forward = history == "forward" && browser_->CanGoForward();
  const bool elsewhere = !target_url.empty() || back || forward;
  // One recovery at a time: a reload joins the one on its way. One that goes somewhere else takes
  // its place, as a navigation does on a live page, and those who wait for the first get the page
  // the second loads.
  const bool dispatch = !recovery_requested_ || recovery_stopped_ || elsewhere;
  recovery_stopped_ = false;
  if (!recovery_requested_) {
    recovery_after_renderer_ = failed_renderer_views_;
    recovery_after_navigation_ = frame->second.navigation;
    recovery_requested_ = true;
  }
  Navigation nav;
  nav.frame = main_frame_id_;
  nav.url = target_url.empty() ? frame->second.url : target_url;
  nav.api = !target_url.empty() ? "page.goto"
            : back          ? "page.goBack"
            : forward       ? "page.goForward"
                            : "page.reload";
  nav.timeout = timeout;
  nav.wait = wait;
  nav.next = true;
  // The page the first was loading may be there already. It is not this one's.
  nav.after = elsewhere ? frame->second.navigation : recovery_after_navigation_;
  nav.previous_loader = frame->second.loader;
  nav.dispatched = true;
  nav.recovery = true;
  nav.native_download_after = engine_.downloads()->NavigationSequence();
  operation_frames_[id] = main_frame_id_;
  operation_sessions_[id] = frame->second.session;
  navigations_[id] = std::move(nav);
  if (dispatch) {
    // The page that slept keeps its scroll position, not one it left for.
    if (elsewhere) {
      left_.reset();
      ForgetNote();
    }
    if (!target_url.empty())
      browser_->GetMainFrame()->LoadURL(target_url);
    else if (back)
      browser_->GoBack();
    else if (forward)
      browser_->GoForward();
    else
      browser_->Reload();
  }
  CheckNavigations();
}
