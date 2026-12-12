// SPDX-License-Identifier: MIT
#pragma once
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include "include/cef_command_line.h"
#include "include/cef_values.h"
namespace suitecut::browser {
using Clock = std::chrono::steady_clock;
using Dict = CefRefPtr<CefDictionaryValue>;
// Network.enable buffer sizes: the largest integer the protocol accepts, so
// Chromium's own limits apply instead of a suitecut-chosen one.
inline constexpr int kDevToolsBufferBytes = std::numeric_limits<int>::max();
// False under --suitecut-private-bodies=off: the host reads no response body. A process without
// a CEF command line (a unit test that never starts CEF) reads the switch as absent.
inline bool ResponseBodiesEnabled() {
  static const bool enabled = [] {
    const auto line = CefCommandLine::GetGlobalCommandLine();
    return !line || line->GetSwitchValue("suitecut-private-bodies") != "off";
  }();
  return enabled;
}
// The response-body buffers of a page's or worker's Network.enable. A host that reads no bodies
// gets none: Chromium otherwise keeps every body the page loads, in the renderer and in the
// network service, for the page's lifetime.
inline int DevToolsResponseBufferBytes() {
  return ResponseBodiesEnabled() ? kDevToolsBufferBytes : 0;
}
// How often the deadline timer of a page or of a context's worker broker ticks: every 10 ms
// while work is pending. While only network retention records (late ExtraInfo receipts, auth
// correlations) remain, nothing waits on a precise tick: they expire on their own within 30 s
// and anything that arrives for them wakes the timer, so it then ticks at the passive interval.
inline constexpr int64_t kDeadlineIntervalMs = 10;
inline constexpr int64_t kPassiveDeadlineIntervalMs = 1000;
// A byte count or offset on the wire: an integer while it fits an int, as
// every client expects, and a double (exact to 2^53) only beyond that.
inline void SetByteCount(const Dict& dict, const char* key, size_t value) {
  if (value <= static_cast<size_t>(std::numeric_limits<int>::max()))
    dict->SetInt(key, static_cast<int>(value));
  else
    dict->SetDouble(key, static_cast<double>(value));
}
double Now();
Dict Header(const char* type);
std::string Json(Dict dict);
std::string Literal(const std::string& text);
std::string HandleNamespace();
}  // namespace suitecut::browser
