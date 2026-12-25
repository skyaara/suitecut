auto Source::OnAudioStreamError(CefRefPtr<CefBrowser> browser, const CefString& message) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnAudioStreamError(browser, message);
  audio_valid_ = false;
  AudioFailed("Native audio capture failed: " + message.ToString());
}

// Audio failures may arrive on the capture thread. Serialize their ownership
// decision with page close on UI; closing_page_ and context state are UI-owned.
auto Source::AudioFailed(std::string message) -> void {
  auto report = [self = CefRefPtr<Source>(this), alive = engine_.Alive(), message] {
    if (!*alive || self->closing_page_ || self->stopped_) return;
    const auto contexts = self->engine_.contexts();
    // A pending, cancelable beforeunload dialog is not a committed close.
    const bool committed = contexts->PageClosePending(self->page_id_) &&
                           !contexts->BeforeUnloadCloseToken(self->page_id_);
    if (committed) return;
    self->Error(message.c_str());
  };
  if (CefCurrentlyOn(TID_UI)) {
    report();
  } else if (!CefPostTask(TID_UI, new Task(std::move(report))) && !stopped_) {
    // UI is shutting down, and Error() would read and close the page from this
    // thread. Queue the packet alone on the locked writer instead. A source
    // whose reader already stopped is closing deliberately; an audio error
    // then is part of teardown, not a capture failure.
    ErrorPacket((message + " (UI dispatch rejected)").c_str());
  }
}
