// SPDX-License-Identifier: MIT
#include "page/source.h"
#include <utility>
namespace suitecut::browser {
namespace {
// A one-shot check that holds no accepted work: idle, viewer handover and
// shutdown fences never wait on a page deciding whether to stop drawing.
// How often a page that something still needs is looked at again.
constexpr double kLivenessRecheckMs = 5000;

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
//
// The grace outlasts an agent's pause between steps: a page that hid and
// showed between an observation and the action chosen from it would fire
// visibilitychange each time, and pages that refetch or re-render on it
// (TanStack Query and SWR do by default) would change under the agent.
void Source::KeepLive(double ms) {
  // A layer page draws only while its app shows it, in any session.
  if ((!hide_unneeded_ && !LayerPage()) || ChromeWindowMode() || closing_page_) return;
  live_until_ = std::max(live_until_, Now() + ms);
  if (page_hidden_) SetPageHidden(false);
  ScheduleLivenessCheck(live_until_ - Now() + 10);
}

bool Source::NeedsLive(size_t own_operations) {
  if (layer_shown_) return true;
  const auto recordings = engine_.recordings();
  if (Now() < live_until_ || operations_.Size() > own_operations || frame_transport_enabled_ ||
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

void Source::ScheduleLivenessCheck(double wait_ms) {
  if (liveness_check_pending_ || !browser_ || closing_page_) return;
  liveness_check_pending_ = true;
  CefPostDelayedTask(TID_UI, new LivenessTask(this), static_cast<int64_t>(std::max(50.0, wait_ms)));
}

void Source::CheckLiveness() {
  liveness_check_pending_ = false;
  if (!browser_ || closing_page_ || page_hidden_) return;
  if (Now() < live_until_) {
    ScheduleLivenessCheck(live_until_ - Now() + 10);
    return;
  }
  // A viewer, subscription, recording, stream, trace or command still holds
  // the page. Not every end of those is a command (a viewer's port closing, a
  // recording reaching its limit), so look again rather than wait for one.
  if (NeedsLive()) {
    ScheduleLivenessCheck(kLivenessRecheckMs);
    return;
  }
  SetPageHidden(true);
}

void Source::SetPageHidden(bool hidden) {
  if (!browser_ || page_hidden_ == hidden) return;
  page_hidden_ = hidden;
  // Focus emulation holds a capturer on the page, and Chromium keeps a
  // captured page visible and drawing whatever its host says. A hidden page
  // needs no emulated focus; it gets it back before anything runs on it.
  SetFocusEmulation(!hidden);
#if defined(__APPLE__)
  // A windowed page stops drawing with its view hidden; WasHidden is OSR's.
  if (layer_) {
    layer_->SetDrawing(!hidden);
    return;
  }
#endif
  // The retained picture is from before the page hid. Whoever subscribes,
  // records or streams next waits for the paint of the page as it is now.
  if (hidden) native_view_stale_ = unpainted_since_hidden_ = true;
  browser_->GetHost()->WasHidden(hidden);
  // A shown page paints again at once, so a viewer or a capture never waits
  // on the next change of a static page.
  if (!hidden) Repaint();
}

// Without shared textures CEF answers an Invalidate inside the call, with the
// pixels it already has. OnPaint must know those from a new picture of the page.
void Source::Repaint(PaintElementType type) {
  const bool outer = std::exchange(repainting_, true);
  browser_->GetHost()->Invalidate(type);
  repainting_ = outer;
}
}  // namespace suitecut::browser
