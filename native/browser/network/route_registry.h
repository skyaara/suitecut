// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include "context/context_route_registration.h"
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "network/network_glob.h"

namespace suitecut {
// UI-thread routing order. Each intercepted request retains its original URL
// match set; fallback changes to the outgoing URL never rematch later handlers.
class NativeRouteRegistry {
 public:
  struct Plan {
    std::vector<std::string> candidates;
    size_t next = 0;
    std::vector<uint64_t> generations;
    Plan() = default;
    Plan(std::vector<std::string> ids, size_t cursor) : candidates(std::move(ids)), next(cursor) {}
    size_t bytes() const {
      size_t value =
          candidates.capacity() * sizeof(std::string) + generations.capacity() * sizeof(uint64_t);
      for (const auto& id : candidates) value += id.capacity();
      return value;
    }
    Plan Single(size_t index) const {
      Plan result;
      if (index < candidates.size() && index < generations.size()) {
        result.candidates.push_back(candidates[index]);
        result.generations.push_back(generations[index]);
      }
      return result;
    }
  };
  struct Invocation {
    std::string registration;
    bool exhausted = false;
    std::shared_ptr<NativeContextRouteRegistration> policy;
    NativeRouteRegistrationOrder order{};
  };
  bool Register(std::string id, std::string pattern, int times, bool context = false,
                NativeRouteRegistrationOrder order = {}) {
    Prune();
    if (id.empty() || pattern.empty() || times < 0 ||
        serial_ == std::numeric_limits<uint64_t>::max() ||
        std::any_of(
            registrations_.begin(), registrations_.end(),
            [&](const Registration& route) { return route.ID() == id; }))
      return false;
    if (!order) {
      const auto reserved = NativeRouteRegistrationOrder::Reserve();
      if (!reserved) return false;
      order = *reserved;
    }
    if (std::any_of(registrations_.begin(), registrations_.end(),
                    [&](const Registration& route) { return route.order == order; }))
      return false;
    Insert({std::move(id), std::move(pattern), times, context, ++serial_, {}, order, {}});
    return true;
  }
  bool RegisterContext(std::shared_ptr<NativeContextRouteRegistration> policy) {
    Prune();
    if (!policy || !policy->available() || serial_ == std::numeric_limits<uint64_t>::max() ||
        std::any_of(registrations_.begin(), registrations_.end(), [&](const Registration& route) {
          return route.ID() == policy->id() || route.order == policy->order();
        }))
      return false;
    const auto order = policy->order();
    Insert({{}, {}, 0, true, ++serial_, std::move(policy), order, {}});
    return true;
  }
  void Remove(const std::string& id) {
    registrations_.erase(
        std::remove_if(registrations_.begin(), registrations_.end(),
                       [&](const Registration& route) { return id.empty() || route.ID() == id; }),
        registrations_.end());
  }
  bool RemoveContext(const std::shared_ptr<NativeContextRouteRegistration>& policy) {
    if (!policy) return false;
    const auto found =
        std::find_if(registrations_.begin(), registrations_.end(),
                     [&](const Registration& entry) { return entry.shared == policy; });
    if (found == registrations_.end()) return false;
    registrations_.erase(found);
    return true;
  }
  Plan Match(const std::string& original_url) const {
    Plan plan;
    // Public Page handlers always take precedence over context policy;
    // each scope independently retains reverse registration order.
    for (const bool context : {false, true})
      for (auto route = registrations_.rbegin(); route != registrations_.rend(); ++route)
        if (route->context == context && route->Available() && route->glob.Matches(original_url)) {
          plan.candidates.push_back(route->ID());
          plan.generations.push_back(route->generation);
        }
    return plan;
  }
  bool Allows(const Plan& plan, const std::string& actual_url) const {
    for (size_t index = plan.next; index < plan.candidates.size(); ++index)
      for (const auto& route : registrations_)
        if (Matches(route, plan, index) && route.glob.Matches(actual_url)) return true;
    return false;
  }
  bool HasNext(const Plan& plan) const {
    for (size_t index = plan.next; index < plan.candidates.size(); ++index)
      if (std::any_of(registrations_.begin(), registrations_.end(),
                      [&](const Registration& route) { return Matches(route, plan, index); }))
        return true;
    return false;
  }
  std::optional<Invocation> Next(Plan& plan) {
    while (plan.next < plan.candidates.size()) {
      const auto index = plan.next++;
      const auto route =
          std::find_if(registrations_.begin(), registrations_.end(),
                       [&](const Registration& entry) { return Matches(entry, plan, index); });
      if (route == registrations_.end()) continue;
      bool exhausted = false;
      if (route->shared) {
        if (!route->shared->Consume(exhausted)) continue;
      } else
        exhausted = route->remaining > 0 && --route->remaining == 0;
      Invocation invocation{route->ID(), exhausted, route->shared, route->order};
      if (exhausted) registrations_.erase(route);
      return invocation;
    }
    return std::nullopt;
  }
  std::vector<std::string> PageIDs() const {
    std::vector<std::string> ids;
    for (const auto& route : registrations_)
      if (!route.context) ids.push_back(route.ID());
    return ids;
  }
  size_t size() const { return registrations_.size(); }
  bool empty() const {
    return std::none_of(registrations_.begin(), registrations_.end(),
                        [](const Registration& route) { return route.Available(); });
  }
  void Clear() { registrations_.clear(); }

 private:
  struct Registration {
    std::string id, pattern;
    int remaining = 0;
    bool context = false;
    uint64_t generation = 0;
    std::shared_ptr<NativeContextRouteRegistration> shared;
    NativeRouteRegistrationOrder order;
    NativeURLGlob glob;  // Compiled once at registration; requests never expand braces.
    const std::string& ID() const { return shared ? shared->id() : id; }
    const std::string& Pattern() const { return shared ? shared->pattern() : pattern; }
    bool Available() const { return !shared || shared->available(); }
  };
  void Insert(Registration route) {
    route.glob = NativeURLGlob(route.Pattern());
    const auto position =
        std::lower_bound(registrations_.begin(), registrations_.end(), route.order,
                         [](const Registration& current, NativeRouteRegistrationOrder order) {
                           return current.order < order;
                         });
    registrations_.insert(position, std::move(route));
  }
  static bool Matches(const Registration& route, const Plan& plan, size_t index) {
    return index < plan.generations.size() && route.generation == plan.generations[index] &&
           route.ID() == plan.candidates[index] && route.Available();
  }
  void Prune() {
    std::erase_if(registrations_, [](const Registration& route) { return !route.Available(); });
  }
  uint64_t serial_ = 0;
  std::vector<Registration> registrations_;
};
}  // namespace suitecut
