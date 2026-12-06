// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "work/command_framer.h"
#include "work/operation_registry.h"
#include "input/action_pauses.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <random>
#include <vector>

// Deliberately retains the simple byte-at-a-time specification: lines of any
// length, a NUL is terminal. Differential
// tests compare every transport boundary, error state and delivered byte.
struct ReferenceFramer {
  std::string pending;
  bool failed = false;
  bool Push(std::string_view bytes, std::vector<std::string>& delivered, size_t reject) {
    if (failed) return false;
    for (char byte : bytes) {
      if (byte == '\n') {
        delivered.push_back(std::move(pending));
        if (delivered.size() == reject) {
          failed = true;
          return false;
        }
        pending.clear();
      } else {
        if (byte == '\0') {
          failed = true;
          return false;
        }
        pending += byte;
      }
    }
    return true;
  }
};
int main(int argc, char** argv) {
  const unsigned count = argc > 1 ? std::stoul(argv[1]) : 1000000;
  std::mt19937 random(0x41c0ffee);
  for (unsigned iteration = 0; iteration < count; ++iteration) {
    SuiteCutCommandFramer actual;
    ReferenceFramer reference;
    std::vector<std::string> a, b;
    std::string stream;
    const auto length = iteration % 1024 == 0 ? 65530 + random() % 20 : random() % 512;
    // Uniform bytes hold a newline once in 256, so a stream of them rarely has
    // two lines. Every other stream is line-dense: several lines to a transport
    // span, empty lines, and enough deliveries to reach every reject count.
    const bool dense = iteration % 2 == 1;
    for (size_t i = 0; i < length; ++i) {
      const auto byte = random() % 256;
      stream += dense && byte >= 208 ? '\n' : char(byte);
    }
    // Two streams in three carry no NUL, the terminal error.
    if (iteration % 3 != 1)
      for (char& byte : stream)
        if (byte == '\0') byte = 'x';
    if (iteration % 1024 == 0) stream.assign(length, 'x');
    if (iteration % 2 == 0) stream += '\n';
    const auto reject = iteration % 7 == 0 ? 1 + random() % 8 : 0;
    for (size_t offset = 0; offset < stream.size();) {
      const auto n = std::min(stream.size() - offset, size_t(1 + random() % 129));
      auto bytes = std::string_view(stream).substr(offset, n);
      const bool left = actual.Push(bytes, [&](std::string line) {
        a.push_back(std::move(line));
        return a.size() != reject;
      });
      const bool right = reference.Push(bytes, b, reject);
      assert(left == right && a == b && actual.BufferedBytes() == reference.pending.size());
      assert(actual.End() == (!reference.failed && reference.pending.empty()));
      offset += n;
    }
  }
  SuiteCutOperationRegistry operations;
  std::map<int, SuiteCutOperationRegistry::Entry> model;
  double now = 0;
  uint64_t last_generation = 0;
  for (unsigned iteration = 0; iteration < count; ++iteration) {
    const int id = 1 + random() % 160;
    const auto action = random() % 12;
    if (action < 5) {
      const bool control = action == 4;
      double timeout = random() % 10 ? double(random() % 100) : 0;
      double admitted = now;
      if (iteration % 113 == 0) timeout = std::numeric_limits<double>::quiet_NaN();
      if (iteration % 127 == 0) timeout = -1;
      if (iteration % 131 == 0) admitted = std::numeric_limits<double>::infinity();
      // No operation count limit: only identity and finite clocks decide admission.
      const bool expected =
          std::isfinite(admitted) && std::isfinite(timeout) && timeout >= 0 && !model.contains(id);
      const auto result = control ? operations.BeginControl(id, admitted, timeout)
                                  : operations.Begin(id, admitted, timeout);
      assert(bool(result) == expected);
      if (result) {
        assert(result->generation > last_generation);
        last_generation = result->generation;
        assert(result->control == control &&
               result->deadline_ms == (timeout == 0 ? 0 : admitted + timeout));
        model[id] = *result;
      }
    } else if (action < 8) {
      assert(operations.Finish(id) == bool(model.erase(id)));
    } else if (action == 8) {
      const auto found = model.find(id);
      const uint64_t generation = found == model.end() ? 0 : found->second.generation;
      const double deadline = random() % 2 ? now + random() % 50 : 0;
      const bool expected =
          found != model.end() && (found->second.deadline_ms == 0 ||
                                   (deadline > 0 && deadline <= found->second.deadline_ms));
      assert(operations.BindOriginalDeadline(id, generation, deadline) == expected);
      if (expected) found->second.deadline_ms = deadline;
    } else if (action == 9) {
      now += 1;
      std::vector<int> expired;
      for (const auto& [key, e] : model) {
        assert(operations.IsCurrent(key, e.generation));
        if (e.deadline_ms && now >= e.deadline_ms) expired.push_back(key);
      }
      assert(operations.Expired(now) == expired);
    } else if (action == 10 && iteration % 97 == 0) {
      operations.Clear();
      model.clear();
    }
    const auto found = model.find(id);
    const auto actual = operations.Get(id);
    assert(bool(actual) == (found != model.end()));
    if (actual)
      assert(actual->generation == found->second.generation &&
             actual->deadline_ms == found->second.deadline_ms);
    assert(operations.Size() == model.size());
  }
  operations.Clear();
  assert(operations.Size() == 0);
  // Never manufacture a non-expiring operation from non-finite/negative clocks.
  for (double bad :
       {-1.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
    assert(!operations.Begin(1, 0, bad));
    assert(!operations.BeginControl(1, bad, 1));
  }
  assert(
      !operations.Begin(1, std::numeric_limits<double>::max(), std::numeric_limits<double>::max()));
  // Pauses of many owners interleave; a model says which are held.
  SuiteCutActionPauseRegistry pauses;
  struct Held {
    uint64_t generation, token;
  };
  std::map<int, Held> held;
  unsigned resumed = 0, taken = 0;
  uint64_t last_token = 0;
  for (unsigned iteration = 0; iteration < count; ++iteration) {
    const int id = 1 + random() % 64;
    const uint64_t generation = 1 + iteration;
    const auto found = held.find(id);
    switch (random() % 6) {
      case 0:
      case 1: {
        // An owner holds one pause; a second is refused and leaves the first.
        const auto token = pauses.Pause(id, generation, "actual-token", [&] { ++resumed; });
        assert(bool(token) == (found == held.end()));
        if (token) {
          assert(*token > last_token);
          last_token = *token;
          held[id] = {generation, *token};
        }
        break;
      }
      case 2:
        // Any identity but the exact one takes nothing and resumes nothing.
        if (found == held.end()) {
          assert(!pauses.Take(id, generation, last_token, "actual-token"));
        } else {
          const auto [paused, token] = found->second;
          assert(!pauses.Take(id, paused + 1, token, "actual-token"));
          assert(!pauses.Take(id, paused, token + 1, "actual-token"));
          assert(!pauses.Take(id, paused, token, "wrong-token"));
          assert(!pauses.Take(id + 64, paused, token, "actual-token"));
        }
        break;
      case 3:
        if (found != held.end()) {
          const auto [paused, token] = found->second;
          auto resume = pauses.Take(id, paused, token, "actual-token");
          assert(resume);
          (*resume)();
          ++taken;
          held.erase(found);
          assert(!pauses.Take(id, paused, token, "actual-token"));
        }
        break;
      case 4:
        pauses.Cancel(id);
        held.erase(id);
        break;
      case 5:
        if (iteration % 97 == 0) {
          pauses.Clear();
          held.clear();
        }
        break;
    }
    assert(pauses.Contains(id) == held.contains(id) && pauses.Size() == held.size());
    // Only an exact take runs a continuation; cancel and clear drop it unrun.
    assert(resumed == taken);
  }
  pauses.Clear();
  assert(pauses.Size() == 0 && resumed == taken);
  // Admission refuses identities that cannot cross the wire or resume anything.
  assert(!pauses.Pause(0, 1, "actual-token", [] {}));
  assert(!pauses.Pause(1, 0, "actual-token", [] {}));
  assert(!pauses.Pause(1, SuiteCutActionPauseRegistry::kMaxWireInteger + 1, "actual-token", [] {}));
  assert(!pauses.Pause(1, 1, "", [] {}));
  assert(!pauses.Pause(1, 1, "actual-token", nullptr));
  assert(pauses.Size() == 0);
  std::printf(
      "%u differential framing, %u operation schedules and %u pause schedules passed (seed "
      "0x41c0ffee, %u resumes)\n",
      count, count, count, resumed);
}
