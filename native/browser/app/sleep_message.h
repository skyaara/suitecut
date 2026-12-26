// SPDX-License-Identifier: MIT
// What the browser process sends a renderer whose page is to sleep
// (page/sleep.cc): the time after which the renderer must no longer end.
#pragma once
#include <chrono>

namespace suitecut {
inline constexpr char kSleepMessage[] = "suitecutSleep";
// The renderer goes on; its argument says whether the message came too late.
inline constexpr char kSleepRefusedMessage[] = "suitecutSleepRefused";
// Not 0: Chromium reports no end of a renderer that exited normally.
inline constexpr int kSleepExit = 83;

// Milliseconds on a clock both processes read alike.
inline double SleepClock() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
}  // namespace suitecut
