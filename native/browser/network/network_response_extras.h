// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "include/cef_values.h"

namespace suitecut {
// ExtraInfo names a request but not which of its redirect hops it is about, and no session that
// could be relied on: a worker's come from the page, a moved iframe's from either side. Hand
// receipts out in order to the hops that Chromium promised one for (redirectHasExtraInfo,
// hasExtraInfo), so that a late one never becomes the next hop's headers. Request ids are unique
// in the browser. Request and response receipts each use their own instance.
//
// What waits for a request that is still going has no deadline: a slow server answers when it
// answers. Only what is left once it is over, or came for a request nobody reported, expires.
class NativeNetworkResponseExtras {
 public:
  using Dict = CefRefPtr<CefDictionaryValue>;
  using Apply = std::function<void(const std::string&, Dict)>;
  using Missing = std::function<void(const std::string&, const std::string&)>;
  NativeNetworkResponseExtras(Apply apply, Missing missing, std::string kind = "response")
      : kind_(std::move(kind)), apply_(std::move(apply)), missing_(std::move(missing)) {}
  ~NativeNetworkResponseExtras() { Clear(); }
  // The request was reported: what came before it waits as long as it lives.
  void Live(const std::string& request) {
    if (const auto found = chains_.find(request); found != chains_.end())
      found->second.deadline = 0;
  }
  // Chromium promised a receipt for this hop.
  void Expect(const std::string& request, const std::string& logical) {
    if (closed_ || request.empty() || logical.empty()) return;
    chains_[request].expected.push_back(logical);
    Drain(request);
  }
  // A deadline of 0 is for a request that is still going.
  void Receive(const std::string& request, Dict headers, double deadline) {
    if (closed_ || request.empty() || !headers) return;
    const auto [found, added] = chains_.try_emplace(request);
    if (added) found->second.deadline = deadline;
    found->second.receipts.push_back(headers->Copy(false));
    Drain(request);
  }
  void Complete(const std::string& request, double deadline) {
    if (const auto found = chains_.find(request); found != chains_.end())
      found->second.deadline = deadline;
  }
  // The session that would have brought those of its last hop is closed. Those of a hop before
  // are on their way.
  void Abandon(const std::string& request, const std::string& logical) {
    const auto found = chains_.find(request);
    if (found == chains_.end() || !std::erase(found->second.expected, logical)) return;
    if (found->second.expected.empty()) chains_.erase(found);
    missing_(logical, "Native " + kind_ + " ExtraInfo session closed");
  }
  void Tick(double now) {
    std::vector<std::string> expired;
    for (const auto& [request, chain] : chains_)
      if (chain.deadline && now >= chain.deadline) expired.push_back(request);
    const auto alive = alive_;
    for (const auto& request : expired) {
      const auto found = chains_.find(request);
      if (found == chains_.end()) continue;
      const auto expected = std::move(found->second.expected);
      chains_.erase(found);
      for (const auto& logical : expected) {
        missing_(logical, "Native " + kind_ + " ExtraInfo retention deadline exceeded");
        if (!*alive) return;
      }
    }
  }
  void Clear() {
    closed_ = true;
    *alive_ = false;
    chains_.clear();
  }
  bool NeedsTick() const {
    return std::any_of(chains_.begin(), chains_.end(),
                       [](const auto& row) { return row.second.deadline != 0; });
  }
  size_t requests() const { return chains_.size(); }
  size_t receipts() const {
    size_t count = 0;
    for (const auto& [request, chain] : chains_) count += chain.receipts.size();
    return count;
  }
  // The whole state, for network_order_test.
  std::string Text() const {
    std::string out;
    for (const auto& [request, chain] : chains_) {
      out += request + (chain.deadline ? "!" : ":");
      for (const auto& id : chain.expected) out += id + "?";
      out += std::to_string(chain.receipts.size()) + ";";
    }
    return out;
  }

 private:
  // One of the two is always empty: they are matched as they come.
  struct Chain {
    std::deque<std::string> expected;
    std::deque<Dict> receipts;
    double deadline = 0;
  };
  void Drain(const std::string& request) {
    const auto alive = alive_;
    while (*alive) {
      const auto found = chains_.find(request);
      if (found == chains_.end()) return;
      auto& chain = found->second;
      if (chain.expected.empty() || chain.receipts.empty()) {
        if (chain.expected.empty() && chain.receipts.empty()) chains_.erase(found);
        return;
      }
      const auto logical = std::move(chain.expected.front());
      chain.expected.pop_front();
      const auto headers = std::move(chain.receipts.front());
      chain.receipts.pop_front();
      apply_(logical, headers);
    }
  }
  const std::string kind_;
  Apply apply_;
  Missing missing_;
  std::map<std::string, Chain> chains_;
  bool closed_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
}  // namespace suitecut
