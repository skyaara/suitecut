// SPDX-License-Identifier: MIT
// What the browser process and the renderer of a page that is to sleep say to
// each other (page/sleep.cc). The renderer is asked twice: whether it may end,
// and, once the page has been told that it goes, to end.
#pragma once
#include <chrono>

namespace suitecut {
// (the time after which it is too late, the sleep command, whether to end now)
inline constexpr char kSleepMessage[] = "suitecutSleep";
// (the sleep command, whether it was to end now, whether it was too late, whether the process
// holds this page alone). A renderer that ends sends none.
inline constexpr char kSleepAnswer[] = "suitecutSleepAnswer";
// Not 0: Chromium reports no end of a renderer that exited normally.
inline constexpr int kSleepExit = 83;

// Milliseconds on a clock both processes read alike.
inline double SleepClock() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
}  // namespace suitecut
