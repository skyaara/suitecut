// SPDX-License-Identifier: MIT
#pragma once
#include <functional>
#include <stdexcept>
#include <utility>

namespace suitecut {
// Only Source creation's UI-thread watchdogs use this owner. The delayed CEF
// wrapper retains this state, not Source: cancelling destroys the callback and
// its captures at once, and a later Execute of the wrapper does nothing.
class NativeCreationWatchdog {
 public:
  explicit NativeCreationWatchdog(std::function<void()> callback) : pending_(std::move(callback)) {
    if (!pending_) throw std::invalid_argument("Native creation watchdog callback is missing");
  }
  NativeCreationWatchdog(const NativeCreationWatchdog&) = delete;
  NativeCreationWatchdog& operator=(const NativeCreationWatchdog&) = delete;
  bool Pending() const noexcept { return bool(pending_); }
  // UI-thread only, like Execute. A running callback has already been taken,
  // so cancelling from inside it cannot destroy its captures.
  bool Cancel() noexcept { return bool(std::exchange(pending_, nullptr)); }
  void Execute() {
    if (const auto callback = std::exchange(pending_, nullptr)) callback();
  }

 private:
  std::function<void()> pending_;
};
}  // namespace suitecut
