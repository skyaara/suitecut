// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <functional>
#include <memory>
#include "context/context_route_registration.h"
#include "network/route_callback_receipt.h"
#include "network/page_route_callback_selection.h"
#include <optional>
#include <string>

namespace suitecut {
// UI-thread leases: one for each paused request handed to a client's route
// callback, held until that request is answered or its owner closes.
class NativeRouteCallbackLeases {
 public:
  NativeRouteCallbackLeases() = default;
  NativeRouteCallbackLeases(const NativeRouteCallbackLeases&) = delete;
  NativeRouteCallbackLeases& operator=(const NativeRouteCallbackLeases&) = delete;
  ~NativeRouteCallbackLeases() { Clear(); }
  std::optional<uint64_t> Scope() {
    if (scope_serial_ == UINT64_MAX) return std::nullopt;
    return ++scope_serial_;
  }
  std::optional<uint64_t> Issue(uint64_t scope, const std::string& invocation,
                                std::shared_ptr<NativeContextRouteRegistration> policy = {}) {
    if (!scope || scope > scope_serial_ || invocation.empty() || serial_ == UINT64_MAX)
      return std::nullopt;
    const auto token = ++serial_;
    entries_.emplace(token, Entry{scope, invocation, std::move(policy),
                                  std::make_shared<NativeRouteCallbackReceipt>()});
    return token;
  }
  void Revoke(uint64_t scope, const std::string& invocation) {
    Settle(
        [&](const Entry& entry) { return entry.scope == scope && entry.invocation == invocation; });
  }
  void Close(uint64_t scope) {
    Settle([&](const Entry& entry) { return entry.scope == scope; });
  }
  // No lease count cap; only an exhausted token serial refuses a new lease.
  bool Available() const { return serial_ != UINT64_MAX; }
  size_t size() const { return entries_.size(); }
  size_t SizeForScope(uint64_t scope) const {
    size_t count = 0;
    for (const auto& [token, entry] : entries_)
      if (entry.scope == scope) ++count;
    return count;
  }
  NativeRouteCallbackSnapshot Capture(
      const std::function<bool(const NativeContextRouteRegistration&)>& matches) const {
    NativeRouteCallbackSnapshot result;
    for (const auto& [token, entry] : entries_)
      if (entry.policy && matches(*entry.policy)) result.push_back(entry.receipt);
    return result;
  }
  NativePageRouteCallbackSelection CapturePage(uint64_t scope) const {
    NativePageRouteCallbackSelection result;
    if (!scope || scope > scope_serial_) return result;
    result.scope = scope;
    // A context callback has its shared context registration; plain
    // Page handlers have no such policy. HAR replay is handled natively and
    // does not issue a language callback lease.
    for (const auto& [token, entry] : entries_)
      if (entry.scope == scope && !entry.policy) {
        result.tokens.push_back(token);
        result.receipts.push_back(entry.receipt);
      }
    return result;
  }
  void Clear() {
    for (auto& [token, entry] : entries_) entry.receipt->unavailable_ = true;
    entries_.clear();
  }

 private:
  struct Entry {
    uint64_t scope;
    std::string invocation;
    std::shared_ptr<NativeContextRouteRegistration> policy;
    std::shared_ptr<NativeRouteCallbackReceipt> receipt;
  };
  template <class Selected>
  void Settle(Selected selected) {
    std::erase_if(entries_, [&](const auto& item) {
      if (!selected(item.second)) return false;
      item.second.receipt->settled_ = true;
      return true;
    });
  }
  std::map<uint64_t, Entry> entries_;
  uint64_t serial_ = 0, scope_serial_ = 0;
};
inline NativeRouteCallbackLeases& GlobalRouteCallbackLeases() {
  static NativeRouteCallbackLeases leases;
  return leases;
}
}  // namespace suitecut
