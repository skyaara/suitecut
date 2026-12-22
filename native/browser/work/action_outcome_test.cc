// SPDX-License-Identifier: MIT
#include "work/action_outcome.h"

#include <cassert>

using suitecut::ActionOutcomes;

int main() {
  ActionOutcomes outcomes;
  // A command that is no action claims nothing about input.
  assert(!outcomes.Failed(1, "", false).not_sent && outcomes.Failed(1, "", false).code.empty());
  assert(outcomes.Failed(1, "", true).code == "timeout");
  outcomes.Sent(1);
  assert(!outcomes.Failed(1, "", true).not_sent);

  outcomes.Began(2);
  auto failed = outcomes.Failed(2, "element to receive pointer events\n - <div> intercepts", true);
  assert(failed.not_sent && failed.timed_out && failed.code == "covered");
  // Its own script may have changed the page while it runs, and not once it answered.
  outcomes.InPage(2, true);
  assert(!outcomes.Failed(2, "", true).not_sent && outcomes.Undecided(2));
  outcomes.InPage(2, false);
  assert(outcomes.Failed(2, "", true).not_sent && !outcomes.Undecided(2));
  // A second Began, as a retry makes, does not forget what was sent.
  outcomes.Sent(2);
  outcomes.Began(2);
  assert(!outcomes.Failed(2, "element to be visible", true).not_sent);

  outcomes.Began(3);
  outcomes.Code(3, "notApplicable");
  failed = outcomes.Failed(3, "element to be visible", false);
  assert(failed.code == "notApplicable" && failed.not_sent && !failed.timed_out);
  outcomes.Forget(3);
  assert(!outcomes.Failed(3, "", false).not_sent && outcomes.Failed(3, "", false).code.empty());

  assert(ActionOutcomes::WaitCode("element to be attached (the element this snapshot ref named "
                                  "is no longer in the page)") == "staleReference");
  assert(ActionOutcomes::WaitCode("element to be attached") == "notFound");
  assert(ActionOutcomes::WaitCode("element in the new document after navigation") == "timeout");
  return 0;
}
