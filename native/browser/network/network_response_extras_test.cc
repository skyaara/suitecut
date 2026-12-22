// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include "include/cef_api_hash.h"
#include "network/network_response_extras.h"
using Extras = suitecut::NativeNetworkResponseExtras;
using Dict = Extras::Dict;
Dict Headers(const std::string& value) {
  auto result = CefDictionaryValue::Create();
  result->SetString("actual", value);
  return result;
}
using Pair = std::pair<std::string, std::string>;
int main() {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  std::vector<Pair> seen, missing;
  Extras extras(
      [&](const auto& id, Dict headers) {
        seen.emplace_back(id, headers->GetString("actual").ToString());
      },
      [&](const auto& id, const auto& why) { missing.emplace_back(id, why); });
  // A receipt can come before Chromium says it was one to expect.
  extras.Receive("early", Headers("first"), 0);
  assert(seen.empty() && extras.receipts() == 1);
  extras.Expect("early", "one");
  assert(seen == std::vector<Pair>({{"one", "first"}}));
  assert(extras.requests() == 0 && extras.receipts() == 0);
  // One that comes late belongs to the first hop still waiting, also once the request is over.
  // A hop that was promised none is never expected, so it cannot take another's.
  extras.Expect("late", "one");
  extras.Expect("late", "three");
  extras.Complete("late", 100);
  extras.Receive("late", Headers("of-one"), 100);
  assert(seen.back() == Pair("one", "of-one"));
  extras.Receive("late", Headers("of-three"), 100);
  assert(seen.back() == Pair("three", "of-three") && extras.requests() == 0);
  // A request that is still going waits for as long as it takes.
  extras.Expect("slow", "slow");
  extras.Receive("slow-answer", Headers("sent"), 0);
  assert(!extras.NeedsTick());
  extras.Tick(1e12);
  assert(missing.empty() && extras.requests() == 2);
  extras.Receive("slow", Headers("at-last"), 0);
  extras.Expect("slow-answer", "slow-answer");
  assert(seen.back() == Pair("slow-answer", "sent") && extras.requests() == 0);
  // Only once it is over does what is missing run out.
  extras.Expect("over", "over");
  extras.Complete("over", 100);
  assert(extras.NeedsTick());
  extras.Tick(99);
  assert(missing.empty());
  extras.Tick(100);
  assert(missing.size() == 1 && missing[0].first == "over" &&
         missing[0].second.find("deadline") != std::string::npos && !extras.NeedsTick());
  // A receipt of a request nobody reported runs out too, unless the request is reported.
  extras.Receive("unknown", Headers("unknown"), 100);
  extras.Receive("reported", Headers("reported"), 100);
  extras.Live("reported");
  extras.Tick(100);
  assert(extras.requests() == 1);
  extras.Expect("reported", "reported");
  assert(seen.back() == Pair("reported", "reported") && extras.requests() == 0);
  // A closed session brings no more receipts of the last hop. Those of the hop before still come.
  extras.Expect("closed", "a");
  extras.Expect("closed", "b");
  extras.Abandon("closed", "b");
  extras.Abandon("closed", "b");
  extras.Abandon("never-seen", "c");
  assert(missing.size() == 2 && missing[1].first == "b" &&
         missing[1].second.find("closed") != std::string::npos && extras.requests() == 1);
  extras.Receive("closed", Headers("before"), 100);
  assert(seen.back() == Pair("a", "before") && extras.requests() == 0);
  // No cap on requests, receipts or their size.
  for (int i = 0; i < 5000; ++i) extras.Receive("many" + std::to_string(i), Headers("x"), 100);
  extras.Receive("large", Headers(std::string(9 * 1048577, 'a')), 100);
  assert(extras.requests() == 5001 && extras.receipts() == 5001);
  extras.Clear();
  assert(extras.requests() == 0);
  extras.Receive("after-clear", Headers("x"), 100);
  assert(extras.requests() == 0);
  // A callback may clear its owner while more is waiting.
  Extras* owner = nullptr;
  int applied = 0, missed = 0;
  Extras reentrant(
      [&](const auto&, Dict) {
        ++applied;
        owner->Clear();
      },
      [](const auto&, const auto&) { assert(false); });
  owner = &reentrant;
  reentrant.Receive("id", Headers("one"), 0);
  reentrant.Receive("id", Headers("two"), 0);
  reentrant.Expect("id", "one");
  assert(applied == 1 && reentrant.requests() == 0);
  Extras closing([](const auto&, Dict) { assert(false); },
                 [&](const auto&, const auto&) {
                   ++missed;
                   owner->Clear();
                 });
  owner = &closing;
  closing.Expect("id", "one");
  closing.Expect("id", "two");
  closing.Abandon("id", "one");
  assert(missed == 1 && closing.requests() == 0);
}
