// SPDX-License-Identifier: MIT
// Callback and capture ownership in plain C++, without CEF scheduling.
#include "work/creation_watchdog.h"
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
using Watchdog = suitecut::NativeCreationWatchdog;

struct Capture {
  bool& destroyed;
  std::function<void()> on_destroy;
  Capture(bool& observed, std::function<void()> done)
      : destroyed(observed), on_destroy(std::move(done)) {}
  ~Capture() {
    if (on_destroy) on_destroy();
    destroyed = true;
  }
};
static auto Captured(bool& destroyed, std::function<void()> done = {}) {
  return std::make_shared<Capture>(destroyed, std::move(done));
}
int main() {
  size_t controls = 0;
  // Cancelling destroys the captures at once; the scheduler may go on holding
  // the same now-inert state.
  {
    bool destroyed = false;
    int calls = 0;
    auto capture = Captured(destroyed);
    auto queued = std::make_shared<Watchdog>([capture, &calls] { ++calls; });
    capture.reset();
    assert(queued->Pending() && !destroyed);
    assert(queued->Cancel() && destroyed && !queued->Pending());
    queued->Execute();
    queued->Execute();
    assert(calls == 0 && !queued->Cancel());
    ++controls;
  }
  // A watchdog that comes due fires once, and its captures go with it.
  {
    bool destroyed = false;
    int calls = 0;
    auto capture = Captured(destroyed);
    auto queued = std::make_shared<Watchdog>([capture, &calls] { ++calls; });
    capture.reset();
    queued->Execute();
    assert(calls == 1 && destroyed);
    queued->Execute();
    assert(calls == 1);
    ++controls;
  }
  // Cancelling or executing again from inside the callback leaves the running
  // callback and its captures alone.
  {
    bool destroyed = false;
    std::shared_ptr<Watchdog> queued;
    auto capture = Captured(destroyed);
    queued = std::make_shared<Watchdog>([capture, &queued, &destroyed] {
      assert(!queued->Pending() && !queued->Cancel() && !destroyed);
      queued->Execute();
      assert(!destroyed);
    });
    capture.reset();
    queued->Execute();
    assert(destroyed);
    ++controls;
  }
  // A wrapper CEF refused to post destroys its callback.
  {
    bool destroyed = false;
    auto capture = Captured(destroyed);
    auto queued = std::make_shared<Watchdog>([capture] {});
    const std::weak_ptr<Watchdog> handle = queued;
    capture.reset();
    queued.reset();
    assert(handle.expired() && destroyed);
    ++controls;
  }
  // Cancelling breaks the owner's cycle through its own callback.
  {
    struct SourceOwner {
      std::weak_ptr<Watchdog> watchdog;
    };
    auto source = std::make_shared<SourceOwner>();
    const std::weak_ptr<SourceOwner> observed = source;
    auto queued = std::make_shared<Watchdog>([source] {});
    source->watchdog = queued;
    source.reset();
    assert(!observed.expired());
    assert(queued->Cancel() && observed.expired());
    ++controls;
  }
  // A capture's destructor may cancel again.
  {
    bool destroyed = false;
    std::weak_ptr<Watchdog> handle;
    auto capture = Captured(destroyed, [&] {
      const auto actual = handle.lock();
      assert(actual && !actual->Pending() && !actual->Cancel());
    });
    auto queued = std::make_shared<Watchdog>([capture] {});
    handle = queued;
    capture.reset();
    assert(queued->Cancel() && destroyed);
    ++controls;
  }
  // A callback's exception reaches the caller and still ends its captures.
  {
    bool destroyed = false;
    auto capture = Captured(destroyed);
    auto queued = std::make_shared<Watchdog>(
        [capture] { throw std::runtime_error("original watchdog failure"); });
    capture.reset();
    try {
      queued->Execute();
      assert(false);
    } catch (const std::runtime_error& error) {
      assert(std::string(error.what()) == "original watchdog failure");
    }
    assert(destroyed && !queued->Pending());
    ++controls;
  }
  // An empty callback is refused.
  {
    bool refused = false;
    try {
      const Watchdog empty({});
    } catch (const std::invalid_argument&) {
      refused = true;
    }
    assert(refused);
    ++controls;
  }
  assert(controls == 8);
  std::cout << "Native creation watchdog: " << controls << " controls passed\n";
}
