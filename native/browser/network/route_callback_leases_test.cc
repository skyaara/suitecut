// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <vector>
#include "network/route_callback_leases.h"
int main() {
  suitecut::NativeRouteCallbackLeases leases;
  const auto scope = leases.Scope();
  assert(scope);
  const auto issued = leases.Issue(*scope, "physical-invocation");
  assert(issued);
  // Only the exact scope and invocation settle a lease.
  auto receipt = leases.CapturePage(*scope).receipts.at(0);
  leases.Revoke(*scope + 1, "physical-invocation");
  leases.Revoke(*scope, "forged");
  assert(leases.size() == 1 && !receipt->settled());
  leases.Revoke(*scope, "physical-invocation");
  assert(!leases.size() && receipt->settled());
  // Closing a scope settles all it still holds, and nothing else.
  const auto other = leases.Scope();
  assert(other && leases.Issue(*other, "elsewhere"));
  for (size_t i = 0; i < 1000; ++i)
    assert(leases.Issue(*scope, std::to_string(i) + std::string(200, 'i')));
  assert(leases.Available() && leases.SizeForScope(*scope) == 1000);
  leases.Close(*scope);
  assert(leases.size() == 1 && leases.SizeForScope(*other) == 1);
  // Clearing the book is not a receipt.
  receipt = leases.CapturePage(*other).receipts.at(0);
  leases.Clear();
  assert(!leases.size() && !receipt->settled() && receipt->unavailable());
}
