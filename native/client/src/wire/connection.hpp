// SPDX-License-Identifier: MIT
#pragma once
#include "suitecut/json.hpp"
#include "suitecut/transport.hpp"
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace suitecut::detail {
using Deadline = std::chrono::steady_clock::time_point;
// The browser's own answer that a command failed; the connection is as good as before.
// |detail| is the reply's error as it came: CDP's {code, message}, or BiDi's error name.
struct ProtocolError : std::runtime_error {
  ProtocolError(const std::string& text, Json detail)
      : std::runtime_error(text), detail(std::move(detail)) {}
  Json detail;
  // CDP: whether the browser gave this code, and its message if asked.
  bool is(std::int64_t code) const {
    return detail.is_object() && detail.contains("code") && detail.at("code").is_integer() &&
           detail.at("code").as_int() == code;
  }
  std::string message() const {
    return detail.is_object() && detail.contains("message") && detail.at("message").is_string()
               ? detail.at("message").as_string()
               : std::string{};
  }
};
// Owns Chrome and its private CDP pipe. Exactly one persistent I/O thread;
// no network listener, Node process, or per-command thread.
class CdpConnection {
 public:
  static std::unique_ptr<CdpConnection> launch(const LaunchOptions&);
  // Generic JSON-RPC WebSocket transport (e.g. WebDriver BiDi), with no CDP
  // Browser.getVersion probe or browser-specific URL path requirement.
  static std::unique_ptr<CdpConnection> connect_websocket(const LaunchOptions&);
  ~CdpConnection();
  Json call(const std::string& method, Json params, const std::string& session, Deadline);
  std::optional<Json> poll(std::chrono::milliseconds timeout = std::chrono::milliseconds{0});
  void close();
  // Whether the connection has ended, by close() or by failing. A command that fails on a
  // connection still open failed alone.
  bool closed() const;
  ClientStats stats() const;
  void set_event_handler(std::function<void(const Json&)>);
  // True marks only an actively consumed Page.screencastFrame as disposable
  // public telemetry; other lifecycle/control events remain protected.
  void set_event_handler_with_disposition(std::function<bool(const Json&)>);

 private:
  struct Impl;
  explicit CdpConnection(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
};
// The `failure` of a response's header for |error|; null when only its message is known.
Json failure_of(const std::exception& error);
// Runs |look|, a read of an action's target before any input for it. What it throws says that
// nothing was sent, and whether the target's snapshot reference is what went stale.
Json before_input(const std::function<Json()>& look);
}  // namespace suitecut::detail
