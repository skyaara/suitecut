// SPDX-License-Identifier: MIT
#include "process/app.h"
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <string>
namespace suitecut::browser {
App::App(Writer& writer) : writer_(writer), startup_started_(Now()) {}

auto App::GetBrowserProcessHandler() -> CefRefPtr<CefBrowserProcessHandler> { return this; }

auto App::OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) -> void {
  RegisterSuiteCutInitScheme(registrar);
}

auto App::OnBeforeCommandLineProcessing(const CefString&, CefRefPtr<CefCommandLine> command)
    -> void {
#if defined(__APPLE__)
  // Disposable incognito automation profiles have no durable cookie secrets
  // to protect. Chromium otherwise queries the shared Safe Storage key even
  // for these sessions, prompting again after every ad-hoc signed rebuild.
  // Use its process-local test keychain only for nonpersistent profiles;
  // explicitly persistent profiles retain real OS-backed encryption.
  if (command->GetSwitchValue("suitecut-persistent-profile") != "1")
    command->AppendSwitch("use-mock-keychain");
#endif
  // No Chrome components, in a disposable profile and in a persistent one
  // (--suitecut-persistent-profile=1) alike. The switch registers none of
  // them, so none is downloaded, updated or fetched on demand: on-device
  // models, Widevine, safe-browsing and subresource-filter lists, certificate
  // revocation lists, hyphenation dictionaries and the rest of Chrome's list,
  // about 85 MB per profile, downloaded again on every launch of a disposable
  // one (40% of the CPU of a short session) and checked on a timer for as long
  // as the engine runs. What the engine gives up with them:
  // - DRM video (Widevine) does not play.
  // - A revoked certificate is not caught: Chromium checks revocation only
  //   through its CRLSet component.
  // - Whatever a component would deliver on demand or keep current is absent
  //   or stays as this Chromium build shipped it: hyphenation dictionaries
  //   (on Linux `hyphens: auto` breaks no words), the subresource filter's
  //   rules (it blocks nothing) and the other lists a component refreshes.
  // The standalone browser a person uses keeps them (process/standalone.cc).
  command->AppendSwitch("disable-component-update");
  // CEF has no channel, which Chromium treats as a developer build: it samples
  // the call stacks of the browser, GPU and network processes for metrics this
  // engine never reports. Nothing reads the samples.
  command->AppendSwitch("disable-stack-profiler");
  // Context storage state has one localStorage/IndexedDB/OPFS namespace per
  // origin, including third-party frames. Keep this browser policy explicit.
  std::vector<std::string> disabled_features{"ThirdPartyStoragePartitioning"};
#if defined(__APPLE__)
  // A WebAuthn request otherwise asks macOS whether iCloud Keychain holds
  // passkeys with a synchronous XPC call on the UI thread. When the passkey
  // agent is slow, the whole browser stops answering; on npr.org it froze for
  // minutes. This bundle lacks Apple's passkey entitlement, so it cannot use
  // iCloud Keychain anyway, and Chromium falls back to a local iCloud check.
  disabled_features.emplace_back("WebAuthnICloudKeychainUseDeviceConfiguredForPasskeys");
#endif
  // Chromium paint holding keeps showing the last page after a navigation
  // within one site until the new page paints, and drops every input event
  // sent to the new page until then. An agent's first key press or click on
  // a page it just opened comes inside that window: about one key press in
  // twelve was lost on macOS. Playwright and Puppeteer switch the feature
  // off for the same reason. The cost is what Chrome did before it had the
  // feature: a new page of the same site can show blank for a moment before
  // its first paint. On Linux a transparent or empty offscreen document also
  // needs this to accept input without a screenshot redraw.
  disabled_features.emplace_back("PaintHolding");
  auto disabled = command->GetSwitchValue("disable-features").ToString();
  for (const auto& feature : disabled_features) {
    bool present = false;
    for (size_t start = 0; start <= disabled.size();) {
      const auto end = disabled.find(',', start);
      auto token = disabled.substr(start, end == std::string::npos ? end : end - start);
      const auto first = token.find_first_not_of(" \t");
      const auto last = token.find_last_not_of(" \t");
      if (first != std::string::npos) token = token.substr(first, last - first + 1);
      if (token == feature || token.starts_with(feature + "<") || token.starts_with(feature + ":"))
        present = true;
      if (end == std::string::npos) break;
      start = end + 1;
    }
    if (!present) disabled += (disabled.empty() ? "" : ",") + feature;
  }
  command->AppendSwitchWithValue("disable-features", disabled);
  command->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");
  // Recordings and test runs keep every page at full speed. A shared session
  // hides the pages nobody needs (page/visibility.cc), and those get
  // Chromium's own background throttling, as background tabs do in Chrome.
  if (command->GetSwitchValue("suitecut-background-tabs") != "hidden") {
    command->AppendSwitch("disable-background-timer-throttling");
    command->AppendSwitch("disable-renderer-backgrounding");
  }
#if defined(__linux__)
  if (command->GetSwitchValue("suitecut-headless") == "1") {
    command->AppendSwitchWithValue("ozone-platform", "headless");
    // Keep display-free layout and screenshot pixels free of native scrollbar
    // widgets from startup, without resizing the page during each capture.
    command->AppendSwitch("hide-scrollbars");
    command->AppendSwitch("disable-gpu");
    // Software compositing remains display-free; explicitly select the CEF
    // bundled software GL driver because Chromium removed implicit fallback.
    command->AppendSwitchWithValue("use-gl", "angle");
    command->AppendSwitchWithValue("use-angle", "swiftshader");
    command->AppendSwitch("enable-unsafe-swiftshader");
  }
#endif
}

auto App::OnContextInitialized() -> void {
  auto command = CefCommandLine::GetGlobalCommandLine();
  // CefRect width/height are int: parse strictly (atoi is undefined on
  // overflow) and quit on a value that is not a representable int.
  const auto extent = [](const std::string& text) -> int {
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (text.empty() || errno == ERANGE || end != text.c_str() + text.size() || value < INT_MIN ||
        value > INT_MAX)
      return 0;
    return static_cast<int>(value);
  };
  const int width = extent(command->GetSwitchValue("suitecut-width").ToString());
  const int height = extent(command->GetSwitchValue("suitecut-height").ToString());
  const auto parsed_fps =
      ParseSuiteCutFrameRate(command->GetSwitchValue("suitecut-fps").ToString());
  if (!parsed_fps) {
    CefQuitMessageLoop();
    return;
  }
  const int fps = *parsed_fps;
  const double scale = std::atof(command->GetSwitchValue("suitecut-scale").ToString().c_str());
  const auto pixel_format = command->GetSwitchValue("suitecut-pixel-format").ToString();
  // No suitecut size or scale cap; CEF enforces its own. The physical extent
  // must still fit the int BGRA row stride used by capture.
  if (width < 2 || height < 2 || !std::isfinite(scale) || scale <= 0 ||
      std::ceil(width * scale) + 1 > INT_MAX / 4 || std::ceil(height * scale) + 1 > INT_MAX / 4) {
    CefQuitMessageLoop();
    return;
  }
  if ((pixel_format != "bgra" && pixel_format != "i420") ||
      (pixel_format == "i420" && ((width % 2) || (height % 2)))) {
    CefQuitMessageLoop();
    return;
  }
  CefWindowInfo window;
  window.SetAsWindowless(0);
#if defined(__APPLE__)
  window.shared_texture_enabled =
      CefCommandLine::GetGlobalCommandLine()->GetSwitchValue("suitecut-shared-texture") != "0";
#endif
  CefBrowserSettings settings;
  settings.windowless_frame_rate = fps;
  settings.background_color = CefColorSetARGB(255, 0, 0, 0);
  engine_ = std::make_unique<Engine>(writer_, width, height, scale, pixel_format == "i420", fps);
#if defined(__linux__)
  engine_->BindAcceptedWork(native_work_endpoint_);
#endif
  const suitecut::NativeWorkOriginFrame actual_worker_startup(
      suitecut::NativeWorkOrigin::ResidentWorker(engine_->AcceptedSourceTicket()));
  Dict launch_video;
  int startup_timeout_ms = 0;
  std::string launch_error;
  if (command->HasSwitch("suitecut-record-video") &&
      !suitecut::ParseLaunchVideoOptions(
          command->GetSwitchValue("suitecut-record-video").ToString(),
          command->GetSwitchValue("suitecut-startup-timeout-ms").ToString(), launch_video,
          startup_timeout_ms, launch_error)) {
    writer_.Error(launch_error.c_str());
    CefQuitMessageLoop();
    return;
  }
  if (!engine_->Initialize(launch_video,
                           launch_video ? startup_started_ + startup_timeout_ms : 0)) {
    CefQuitMessageLoop();
    return;
  }
}

auto App::ReleaseSource() -> void { engine_.reset(); }

}  // namespace suitecut::browser
