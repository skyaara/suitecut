// SPDX-License-Identifier: MIT
#include "page/source.h"
namespace suitecut::browser {
namespace {
// A one-shot check that holds no accepted work: idle, viewer handover and
// shutdown fences never wait on a page deciding whether to stop drawing.
class LivenessTask : public CefTask {
 public:
  explicit LivenessTask(CefRefPtr<Source> source) : source_(std::move(source)) {}
  void Execute() override { source_->CheckLiveness(); }

 private:
  CefRefPtr<Source> source_;
  IMPLEMENT_REFCOUNTING(LivenessTask);
};
}  // namespace

// A shared session (`--suitecut-background-tabs=hidden`) keeps a page drawn
// only while something needs its pixels or its frame clock: a viewer, a frame
// subscriber, a recording or stream, a trace taking screenshots, a command in
// progress, or the grace after any of those. Every other page is hidden, as a
// background tab is in Chrome: no painting, no requestAnimationFrame, and the
// renderer's timers throttled. Any command wakes its page before it runs.
void Source::KeepLive(double ms) {
  if (!hide_unneeded_ || ChromeWindowMode() || closing_page_) return;
  live_until_ = std::max(live_until_, Now() + ms);
  if (page_hidden_) SetPageHidden(false);
  ScheduleLivenessCheck();
}

bool Source::NeedsLive() {
  const auto recordings = engine_.recordings();
  if (Now() < live_until_ || operations_.Size() || frame_transport_enabled_ ||
      recordings->HasRecording(page_id_) || recordings->NeedsFrame(page_id_) ||
      recordings->NeedsFrame(page_id_, true))
    return true;
#if defined(OS_LINUX) || defined(__APPLE__)
  if (engine_.streaming()->NeedsFrame(page_id_)) return true;
#endif
#if defined(__APPLE__)
  if (surface_output_) return true;
#endif
  const auto trace = engine_.traces()->Configuration(network_context_id_);
  return trace && trace->screenshots && engine_.traces()->CaptureLease(network_context_id_).context;
}

void Source::ScheduleLivenessCheck() {
  if (liveness_check_pending_ || !browser_ || closing_page_) return;
  liveness_check_pending_ = true;
  const double wait = std::max(50.0, live_until_ - Now() + 10);
  CefPostDelayedTask(TID_UI, new LivenessTask(this), static_cast<int64_t>(wait));
}

void Source::CheckLiveness() {
  liveness_check_pending_ = false;
  if (!browser_ || closing_page_ || page_hidden_) return;
  if (Now() < live_until_) {
    ScheduleLivenessCheck();
    return;
  }
  // A viewer, subscription, recording or command still holds the page. Its
  // end calls KeepLive, which checks again after the grace, so a page that
  // stays needed keeps no timer of its own.
  if (NeedsLive()) return;
  SetPageHidden(true);
}

void Source::SetPageHidden(bool hidden) {
  if (!browser_ || page_hidden_ == hidden) return;
  page_hidden_ = hidden;
  // Focus emulation holds a capturer on the page, and Chromium keeps a
  // captured page visible and drawing whatever its host says. A hidden page
  // needs no emulated focus; it gets it back before anything runs on it.
  SetFocusEmulation(!hidden);
  const auto host = browser_->GetHost();
  host->WasHidden(hidden);
  // A shown page paints again at once, so a viewer or a capture never waits
  // on the next change of a static page.
  if (!hidden) host->Invalidate(PET_VIEW);
}
}  // namespace suitecut::browser
