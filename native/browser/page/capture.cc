// SPDX-License-Identifier: MIT
#include "include/cef_image.h"
#include "include/cef_parser.h"
#include "page/source.h"
namespace suitecut::browser {
[[gnu::noinline]] auto Source::OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                       const RectList& dirty, const void* buffer, int width,
                                       int height) -> void {
  if (auto tab = AdoptedTab(browser))
    return tab->OnPaint(browser, type, dirty, buffer, width, height);
  if (type == PET_VIEW) last_view_delivery_ms_ = Now();
  if (!native_paint_timestamp_) {
    ScreenshotAssertionViewPaint(type, width, height);
    if (ArtifactViewPaint(type, width, height)) {
      (type == PET_VIEW ? view_damage_valid_ : popup_damage_valid_) = false;
      return;
    }
  }
  const double captured = native_paint_timestamp_.value_or(Now());
  if (type == PET_VIEW) {
    // The picture from before the page hid, not one of the page as it is now.
    if (repainting_ && unpainted_since_hidden_) return;
    unpainted_since_hidden_ = false;
    native_view_stale_ = false;
#if defined(__APPLE__)
    native_capture_snapshot_.reset();
#endif
  }
  if (width <= 0 || height <= 0) {
    (type == PET_VIEW ? view_damage_valid_ : popup_damage_valid_) = false;
    return;
  }
  if (type == PET_VIEW) {
    engine_.TracePaint(page_id_, width_, height_, captured, buffer, width, height);
    if (buffer != view_.data() &&
        !SuiteCutUpdateCapture(view_, buffer, width, height, view_damage_valid_ ? frame_width_ : 0,
                               frame_height_, dirty)) {
      view_damage_valid_ = false;
      return;
    }
    view_damage_valid_ = true;
    frame_width_ = width;
    frame_height_ = height;
    // Retain the native CSS view associated with this paint. Pixel/DPR
    // division cannot invert ceil(CSS*DPR), especially for tiny viewports.
    // A late paint from an older, differently sized surface is not video
    // input for the newly requested view; retain the last encoder frame.
    const double native_scale = static_cast<float>(scale_);
    const bool current_view = reported_view_width_ == width_ && reported_view_height_ == height_ &&
                              width == std::ceil(reported_view_width_ * native_scale) &&
                              height == std::ceil(reported_view_height_ * native_scale);
    frame_css_width_ = current_view ? reported_view_width_ : 0;
    frame_css_height_ = current_view ? reported_view_height_ : 0;
    ScreenshotComparisonPaint();
  } else {
    if (buffer != popup_.data() &&
        !SuiteCutUpdateCapture(popup_, buffer, width, height,
                               popup_damage_valid_ ? popup_width_ : 0, popup_height_, dirty)) {
      popup_damage_valid_ = false;
      return;
    }
    popup_damage_valid_ = true;
    popup_width_ = width;
    popup_height_ = height;
  }
  EmitFrame(captured, type == PET_VIEW);
}

#if defined(__APPLE__)
auto Source::OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                const RectList& dirty, const CefAcceleratedPaintInfo& info)
    -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnAcceleratedPaint(browser, type, dirty, info);
  if (type == PET_VIEW) last_view_delivery_ms_ = Now();
  const auto& visible = info.extra.visible_rect;
  const int width = visible.width > 0 ? visible.width : info.extra.coded_size.width;
  const int height = visible.height > 0 ? visible.height : info.extra.coded_size.height;
  ScreenshotAssertionViewPaint(type, width, height);
  if (ArtifactViewPaint(type, width, height)) {
    (type == PET_VIEW ? view_damage_valid_ : popup_damage_valid_) = false;
    return;
  }
  auto& clock = native_paint_clocks_[type == PET_VIEW ? 0 : 1];
  const double native = info.extra.timestamp / 1000.0, now = Now();
  const double captured =
      clock.Map(native, now, engine_.recordings()->CaptureClockFrozen(page_id_),
                info.extra.has_capture_counter ? std::optional<uint64_t>(info.extra.capture_counter)
                                               : std::nullopt,
                view_frame_rate_ ? view_frame_rate_ : engine_.CaptureRate());
  if (timing_trace_ && type == PET_VIEW)
    std::fprintf(
        stderr,
        "CLOCK_VIDEO counter=%llu native=%.6f received=%.6f mapped=%.6f offset=%.6f owned=%d\n",
        static_cast<unsigned long long>(info.extra.capture_counter), native, now, captured,
        clock.Offset(), engine_.recordings()->HasRecording(page_id_));
  ++native_paints_;
  const auto trace_config = engine_.traces()->Configuration(network_context_id_);
  const bool trace_pixels = trace_config && trace_config->screenshots &&
                            engine_.traces()->CaptureLease(network_context_id_).context;
  if (surface_output_) SurfaceOutputPaint(type, info);
  // With no subscriber, recording, stream or trace taking frames, nothing
  // reads this paint's pixels on the CPU: skip the readback, as zero-copy
  // recording does. That holds for a page with only the embedding viewer and
  // for a page nobody watches at all, whose every animated 2x frame was
  // otherwise copied off the GPU on the UI thread and dropped. EmitFrame asks
  // for a fresh paint once a consumer arrives.
  if (!frame_transport_enabled_ && !trace_pixels && !engine_.streaming()->NeedsFrame(page_id_) &&
      !engine_.recordings()->NeedsFrame(page_id_) &&
      !engine_.recordings()->NeedsFrame(page_id_, true) && (surface_output_ || type == PET_VIEW)) {
    if (type == PET_VIEW) {
      native_view_stale_ = true;
      // Screenshot comparisons wait on a paint, then capture over
      // DevTools. A page without a viewer returns early here, so it tells them
      // about the paint itself.
      if (!surface_output_) ScreenshotComparisonPaint();
    }
    return;
  }
  if (type == PET_VIEW && native_zero_copy_recording_ && !show_popup_ &&
      !frame_transport_enabled_ && !trace_pixels && width == capture_width_ &&
      height == capture_height_ && !engine_.streaming()->NeedsFrame(page_id_) &&
      engine_.recordings()->NeedsFrame(page_id_)) {
    if (!native_capture_pool_) native_capture_pool_ = std::make_unique<suitecut::MacCapturePool>();
    auto surface = native_capture_pool_->Copy(info.shared_texture_io_surface, visible.x, visible.y,
                                              width, height, true);
    const auto snapshot = surface;
    if (surface &&
        engine_.recordings()->NativeCanvasFrame(page_id_, std::move(surface), captured, {})) {
      native_capture_snapshot_ = snapshot;
      native_view_stale_ = true;
      ScreenshotComparisonPaint();
      return;
    }
  }
  auto& pixels = type == PET_VIEW ? view_ : popup_;
  if (!suitecut::CopyMacSurface(info.shared_texture_io_surface, visible.x, visible.y, width, height,
                                pixels)) {
    // A surface that changed size mid-copy is skipped; the next paint replaces it.
    Degraded("Native IOSurface paint could not be copied safely");
    if (browser_) Repaint(type);
    return;
  }
  native_paint_timestamp_ = captured;
  OnPaint(browser, type, dirty, pixels.data(), width, height);
  native_paint_timestamp_.reset();
}
#endif

#if defined(__APPLE__)
auto Source::SurfaceOutputPaint(PaintElementType type, const CefAcceleratedPaintInfo& info)
    -> void {
  const auto& visible = info.extra.visible_rect;
  const suitecut::SurfaceOutput::Rect rect{
      visible.x, visible.y, visible.width > 0 ? visible.width : info.extra.coded_size.width,
      visible.height > 0 ? visible.height : info.extra.coded_size.height};
  if (type == PET_POPUP) {
    if (popup_held_) return;
    // The popup's rectangle is in the view's CSS pixels; the view paints at
    // the page's scale.
    const suitecut::SurfaceOutput::Rect at{static_cast<int>(std::lround(popup_rect_.x * scale_)),
                                           static_cast<int>(std::lround(popup_rect_.y * scale_)), 0,
                                           0};
    surface_output_->SetPopup(info.shared_texture_io_surface, rect, at);
    if (browser_) Repaint();
    return;
  }
  if (surface_output_->Send(info.shared_texture_io_surface, rect) ==
      suitecut::SurfaceOutput::Sent::closed) {
    // The viewer is gone: the page goes back to the engine's rate, as when
    // it detaches.
    surface_output_.reset();
    if (view_frame_rate_ && browser_) {
      view_frame_rate_ = 0;
      browser_->GetHost()->SetWindowlessFrameRate(engine_.CaptureRate());
    }
  }
}
#endif

auto Source::OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnPopupShow(browser, show);
  show_popup_ = show;
  if (!show) {
    popup_held_ = false;
  } else if (HostMenus()) {
    SelectPopupOpened();
  }
#if defined(__APPLE__)
  if (!show && surface_output_) {
    surface_output_->SetPopup(nullptr, {}, {});
    if (browser_) Repaint();
  }
#endif
  if (show && native_view_stale_ && browser_) Repaint();
  if (!show) {
    popup_.clear();
    EmitFrame();
  }
}

auto Source::OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnPopupSize(browser, rect);
  popup_rect_ = rect;
  popup_rect_.x = std::max(0, std::min(rect.x, width_ - rect.width));
  popup_rect_.y = std::max(0, std::min(rect.y, height_ - rect.height));
  popup_from_x_ = rect.x - popup_rect_.x;
  popup_from_y_ = rect.y - popup_rect_.y;
}

auto Source::GetAudioParameters(CefRefPtr<CefBrowser> browser, CefAudioParameters& params) -> bool {
  if (auto tab = AdoptedTab(browser)) return tab->GetAudioParameters(browser, params);
  // CEF asks this each time the page starts making sound. Its capture mutes
  // the page and marks it captured, which keeps it drawn (Chromium does not
  // hide a captured tab), so a shared session takes a page's sound only for a
  // recording or stream that wants it. Every other page plays its own sound
  // and hides when nobody needs it, as a Chrome tab does.
  if (hide_unneeded_ && !NeedsAudio()) return false;
  params.channel_layout = CEF_CHANNEL_LAYOUT_STEREO;
  params.sample_rate = 48000;
  params.frames_per_buffer = 960;
  return true;
}

auto Source::OnAudioStreamStarted(CefRefPtr<CefBrowser> browser, const CefAudioParameters& params,
                                  int channels) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnAudioStreamStarted(browser, params, channels);
  audio_clock_.Reset();
#if defined(__APPLE__)
  // Audio PTS is process-wide Mach TimeTicks; video PTS is relative to its
  // capture start. Calibrate each to Now(), without anchoring late PCM at
  // delivery. Choose the narrowest bounded clock sample to avoid preemption.
  double width = std::numeric_limits<double>::infinity(), offset = 0;
  for (int i = 0; i < 4; ++i) {
    const double before = Now(), native = suitecut::MacNativeTimeTicksMs(), after = Now();
    if (after - before < width) {
      width = after - before;
      offset = (before + after) / 2 - native;
    }
  }
  native_audio_clock_offset_.store(offset, std::memory_order_relaxed);
#endif
  audio_valid_ = params.sample_rate == 48000 && channels == 2;
  // This runs on the capture thread, and closing the page is UI work.
  if (!audio_valid_) AudioFailed("Unsupported native audio format");
#if defined(__APPLE__)
  // A session launched with --mute-audio plays no sound, captured or not
  // (Chromium then counts no page as audible, so none is captured anyway).
  if (hide_unneeded_ && audio_valid_ &&
      !CefCommandLine::GetGlobalCommandLine()->HasSwitch("mute-audio")) {
    auto playback = std::make_unique<suitecut::AudioMonitor>();
    std::lock_guard lock(playback_mutex_);
    playback_ = playback->Ok() ? std::move(playback) : nullptr;
  }
#endif
}

auto Source::OnAudioStreamPacket(CefRefPtr<CefBrowser> browser, const float** data, int frames,
                                 int64_t pts) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnAudioStreamPacket(browser, data, frames, pts);
  if (!audio_valid_ || frames < 1) return;
  const double received = Now();
  const double epoch =
      std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch())
          .count();
  const double source_offset = native_audio_clock_offset_.load(std::memory_order_relaxed);
  const double timestamp = audio_clock_.Map(
      static_cast<double>(pts), received, epoch,
      std::isfinite(source_offset) ? std::optional<double>(source_offset) : std::nullopt);
  if (timing_trace_) {
    double energy = 0;
    for (int i = 0; i < frames; ++i) energy += data[0][i] * data[0][i];
    std::fprintf(stderr, "CLOCK_AUDIO native=%lld received=%.6f mapped=%.6f offset=%.6f rms=%.6f\n",
                 static_cast<long long>(pts), received, timestamp, source_offset,
                 std::sqrt(energy / frames));
  }
  std::vector<uint8_t> pcm(static_cast<size_t>(frames) * 4);
  for (int frame = 0; frame < frames; ++frame) {
    for (int channel = 0; channel < 2; ++channel) {
      const float value = std::isfinite(data[channel][frame]) ? data[channel][frame] : 0;
      const int sample = static_cast<int>(std::clamp(value, -1.0f, 1.0f) * 32767);
      const auto offset = (static_cast<size_t>(frame) * 2 + channel) * 2;
      pcm[offset] = static_cast<uint8_t>(sample & 255);
      pcm[offset + 1] = static_cast<uint8_t>((sample >> 8) & 255);
    }
  }
#if defined(__APPLE__)
  {
    std::lock_guard lock(playback_mutex_);
    if (playback_) playback_->Play(pcm);
  }
#endif
  engine_.recordings()->Audio(page_id_, pcm, timestamp);
#if defined(OS_LINUX) || defined(__APPLE__)
  engine_.streaming()->Audio(page_id_, pcm, timestamp);
#endif
  auto header = Header("audio");
  header->SetDouble("timestampMs", timestamp);
  header->SetInt("frames", frames);
  SendPacket(header, std::move(pcm));
}

auto Source::OnAudioStreamStopped(CefRefPtr<CefBrowser> browser) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnAudioStreamStopped(browser);
  audio_valid_ = false;
#if defined(__APPLE__)
  std::lock_guard lock(playback_mutex_);
  playback_.reset();
#endif
}

bool Source::NeedsAudio() {
  if (engine_.recordings()->NeedsAudio(page_id_)) return true;
#if defined(OS_LINUX) || defined(__APPLE__)
  return engine_.streaming()->NeedsAudio(page_id_);
#else
  return false;
#endif
}

#include "controllers/media/audio_failure.inc"

auto Source::ScheduleRecordingSnapshot(const std::string& id, int delay) -> void {
  // One snapshot waits per recording; a sooner request (the encoder's, once
  // prepared) replaces a later retry instead of waiting for it.
  const double due = Now() + delay;
  if (recording_snapshot_pending_ == id && recording_snapshot_due_ms_ <= due) return;
  recording_snapshot_pending_ = id;
  recording_snapshot_due_ms_ = due;
  const auto token = ++recording_snapshot_token_;
  CefPostDelayedTask(
      TID_UI, new Task([self = CefRefPtr<Source>(this), alive = engine_.Alive(), id, token] {
        if (!*alive) return;
        if (self->recording_snapshot_pending_ != id || self->recording_snapshot_token_ != token)
          return;
        self->recording_snapshot_pending_.clear();
        auto controls = self->engine_.recordings();
        if (!self->browser_ || !controls->Owns(id, self->page_id_) ||
            controls->Phase(id) != "starting" || controls->Status(id).input_frames)
          return;
        self->Repaint();
        // A busy animated source must await its capture-time frame, never a
        // retimestamped warmup image. Only a quiet compositor needs a snapshot.
        if (Now() - self->last_view_delivery_ms_ < 100) {
          self->ScheduleRecordingSnapshot(id, 100);
          return;
        }
#if defined(__APPLE__)
        if (self->native_view_stale_ && self->native_capture_snapshot_)
          controls->NativeCanvasFrame(self->page_id_, self->native_capture_snapshot_, Now(), {});
        else
          self->EmitFrame();
#else
        self->EmitFrame();
#endif
        // A quiet page may answer neither: CEF need not repaint for the
        // invalidation, and with no retained picture the snapshot emits
        // nothing. Ask again until the recording has its first frame.
        self->ScheduleRecordingSnapshot(id, 100);
      }),
      delay);
}

auto Source::ChromeScreencastStart() -> void {
  auto params = CefDictionaryValue::Create();
  params->SetString("format", "jpeg");
  params->SetInt("quality", 90);
  // Only the capture extent is requested; without one, Chromium sends
  // its own full-size frames. suitecut imposes no screencast size cap.
  if (capture_width_ > 0) params->SetInt("maxWidth", capture_width_);
  if (capture_height_ > 0) params->SetInt("maxHeight", capture_height_);
  chrome_screencast_requested_ms_ = Now();
  SendDevTools("Page.startScreencast", params);
}

auto Source::ChromeScreencastUpdate() -> void {
  if (!browser_ || closing_page_) return;
#if defined(OS_LINUX) || defined(__APPLE__)
  const bool publishing = engine_.streaming()->NeedsFrame(page_id_);
#else
  const bool publishing = false;
#endif
  const bool wanted = ready_ && (frame_transport_enabled_ || publishing ||
                                 engine_.recordings()->NeedsFrame(page_id_) ||
                                 engine_.recordings()->NeedsFrame(page_id_, true));
  if (wanted != chrome_screencast_) {
    chrome_screencast_ = wanted;
    if (wanted)
      ChromeScreencastStart();
    else
      SendDevTools("Page.stopScreencast", nullptr);
  } else if (wanted && Now() - chrome_screencast_requested_ms_ > 1000) {
    // A navigation to another renderer can drop the pending request.
    ChromeScreencastStart();
  }
  // Consumers start and stop without notifying the page; poll for them.
  CefPostDelayedTask(TID_UI, new Task([self = CefRefPtr<Source>(this), alive = engine_.Alive()] {
                       if (*alive) self->ChromeScreencastUpdate();
                     }),
                     250);
}

auto Source::ChromeScreencastFrame(Dict params) -> void {
  auto ack = CefDictionaryValue::Create();
  ack->SetInt("sessionId", params->GetInt("sessionId"));
  SendDevTools("Page.screencastFrameAck", ack);
  // CEF's Chrome-style windows deliver one screencast frame per start rather
  // than one per visual change, so request the next frame at about 30 fps.
  const double wait = std::max(0.0, 33 - (Now() - chrome_screencast_requested_ms_));
  CefPostDelayedTask(TID_UI, new Task([self = CefRefPtr<Source>(this), alive = engine_.Alive()] {
                       if (*alive && self->chrome_screencast_ && !self->closing_page_)
                         self->ChromeScreencastStart();
                     }),
                     static_cast<int64_t>(wait));
  const auto metadata = params->GetDictionary("metadata");
  const auto jpeg = CefBase64Decode(params->GetString("data"));
  if (!metadata || !jpeg || !jpeg->GetSize()) return;
  std::vector<uint8_t> bytes(jpeg->GetSize());
  jpeg->GetData(bytes.data(), bytes.size(), 0);
  auto image = CefImage::CreateImage();
  int width = 0, height = 0;
  if (!image->AddJPEG(1.0f, bytes.data(), bytes.size())) return;
  const auto bitmap =
      image->GetAsBitmap(1.0f, CEF_COLOR_TYPE_BGRA_8888, CEF_ALPHA_TYPE_OPAQUE, width, height);
  if (!bitmap || width <= 0 || height <= 0 ||
      bitmap->GetSize() != static_cast<size_t>(width) * height * 4)
    return;
  const double captured = Now();
  last_view_delivery_ms_ = captured;
  native_view_stale_ = false;
#if defined(__APPLE__)
  native_capture_snapshot_.reset();
#endif
  view_.resize(bitmap->GetSize());
  bitmap->GetData(view_.data(), view_.size(), 0);
  engine_.TracePaint(page_id_, width_, height_, captured, view_.data(), width, height);
  view_damage_valid_ = true;
  frame_width_ = width;
  frame_height_ = height;
  // The protocol writes whole numbers as JSON integers.
  const auto css = [&](const char* key) {
    return metadata->GetType(key) == VTYPE_INT
               ? metadata->GetInt(key)
               : static_cast<int>(std::lround(metadata->GetDouble(key)));
  };
  frame_css_width_ = css("deviceWidth");
  frame_css_height_ = css("deviceHeight");
  EmitFrame(captured);
}

[[gnu::noinline]] auto Source::EmitFrame(double timestamp, bool clocked_capture) -> void {
  if (native_view_stale_) {
    if (frame_transport_enabled_ && browser_) Repaint();
    return;
  }
  if (!ready_ || view_.empty()) return;
  const bool recording_viewport = engine_.recordings()->NeedsFrame(page_id_, true);
  bool recording_canvas = engine_.recordings()->NeedsFrame(page_id_);
#if defined(OS_LINUX) || defined(__APPLE__)
  const bool publishing = engine_.streaming()->NeedsFrame(page_id_);
#else
  const bool publishing = false;
#endif
  const bool needs_canvas = frame_transport_enabled_ || recording_canvas || publishing;
  // OnPaint still retains the view and feeds traces/screenshots.
  // Compose, fit and convert pixels only for a downstream consumer.
  if (!needs_canvas && !recording_viewport) return;
  std::vector<uint8_t> output;
  const std::vector<uint8_t>* composed = &view_;
  if (show_popup_ && !popup_held_ && !popup_.empty()) {
    output = view_;
    composed = &output;
    const int left = static_cast<int>(std::round(popup_rect_.x * scale_));
    const int top = static_cast<int>(std::round(popup_rect_.y * scale_));
    for (int y = 0; y < popup_height_; ++y) {
      if (top + y < 0 || top + y >= frame_height_) continue;
      const int start = std::max(0, -left);
      const int end = std::min(popup_width_, frame_width_ - left);
      if (end <= start) continue;
      std::memcpy(
          output.data() +
              (static_cast<size_t>(top + y) * frame_width_ + static_cast<size_t>(left + start)) * 4,
          popup_.data() + (static_cast<size_t>(y) * popup_width_ + start) * 4,
          static_cast<size_t>(end - start) * 4);
    }
  }
  // Automatic video consumes the composed paint before the
  // stream/manual-recording fit below. Its worker owns scaling and current CSS fit.
  if (recording_viewport && frame_css_width_ && frame_css_height_)
    engine_.recordings()->ViewportFrame(page_id_, *composed, frame_width_, frame_height_,
                                        frame_css_width_, frame_css_height_, timestamp);
  // Hand one owned BGRA snapshot to the recorder worker. Fitting
  // and color conversion must not consume CEF's next paint budget.
  if (clocked_capture) ++capture_clock_sequence_;
  if (recording_canvas &&
      engine_.recordings()->CanvasFrame(page_id_, *composed, frame_width_, frame_height_, timestamp,
                                        clocked_capture ? capture_clock_sequence_ : 0))
    recording_canvas = false;
  if (!frame_transport_enabled_ && !recording_canvas && !publishing) return;
  if (!needs_canvas) return;
  // Recording dimensions are fixed at launch. Resizing the browser viewport
  // fits its current capture into that canvas, preserving aspect ratio. In
  // particular, odd CSS viewport sizes never reach an even-size I420 writer.
  SuiteCutCaptureRect content_rect;
  if (!SuiteCutCaptureContentRect(frame_width_, frame_height_, capture_width_, capture_height_,
                                  content_rect) ||
      composed->size() != static_cast<size_t>(frame_width_) * frame_height_ * 4) {
    Error("Native capture resize failed");
    return;
  }
  if (frame_width_ != capture_width_ || frame_height_ != capture_height_) {
    std::vector<uint8_t> fitted;
    if (!SuiteCutFitCapture(*composed, frame_width_, frame_height_, capture_width_, capture_height_,
                            fitted)) {
      Error("Native capture resize failed");
      return;
    }
    output = std::move(fitted);
    composed = &output;
  }
  if (i420_) {
    const size_t y_size = static_cast<size_t>(capture_width_) * capture_height_;
    std::vector<uint8_t> planes(y_size * 3 / 2);
    // libyuv's ARGB name describes registers; in little-endian memory its
    // input is BGRA, matching CEF. Use explicit limited-range BT.709.
    if (libyuv::ARGBToI420Matrix(composed->data(), capture_width_ * 4, planes.data(),
                                 capture_width_, planes.data() + y_size, capture_width_ / 2,
                                 planes.data() + y_size * 5 / 4, capture_width_ / 2,
                                 &libyuv::kArgbH709Constants, capture_width_,
                                 capture_height_) != 0) {
      Error("Native pixel conversion failed");
      return;
    }
    output = std::move(planes);
  } else if (composed != &output)
    output = *composed;
  if (recording_canvas) engine_.recordings()->Frame(page_id_, output, timestamp);
#if defined(OS_LINUX) || defined(__APPLE__)
  if (publishing) engine_.streaming()->Frame(page_id_, output, timestamp);
#endif
  if (!frame_transport_enabled_) return;
  auto header = Header("frame");
  header->SetString("pixelFormat", i420_ ? "i420" : "bgra");
  // CSS dimensions are proven only by a current-viewport OnPaint.
  // A pending resize can still publish the old canvas; advertise it as unknown.
  if (frame_css_width_ && frame_css_height_) {
    auto viewport = CefDictionaryValue::Create();
    viewport->SetInt("width", frame_css_width_);
    viewport->SetInt("height", frame_css_height_);
    header->SetDictionary("viewport", viewport);
  } else
    header->SetNull("viewport");
  auto rect = CefDictionaryValue::Create();
  rect->SetInt("x", content_rect.x);
  rect->SetInt("y", content_rect.y);
  rect->SetInt("width", content_rect.width);
  rect->SetInt("height", content_rect.height);
  header->SetDictionary("contentRect", rect);
  header->SetDouble("timestampMs", timestamp);
  header->SetInt("width", capture_width_);
  header->SetInt("height", capture_height_);
  SendPacket(header, std::move(output));
}

}  // namespace suitecut::browser
