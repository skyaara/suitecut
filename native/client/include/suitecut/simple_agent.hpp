// SPDX-License-Identifier: MIT
#pragma once
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include "suitecut/agent_driver.hpp"
#include "suitecut/observation.hpp"
#include <utility>
#include <vector>

namespace suitecut {
// Three synchronous tools over the existing native driver. Borrows driver;
// host serializes calls and destroys this wrapper before its driver/browser.
// Only refs from the latest semantic observation are accepted. Aliases are
// monotonic and never rebound; observing again retires all previous aliases.
// Browser acknowledgements and optional UI predicates are not task grades.
// observe({boxes?,depth?,frame?|framePath?,mode?:snapshot|frames|dialogs|screenshot,
//          options?:screenshotOptions,scope?:CSS,format?:full|outline|compact,query?,delta?,
//          interactive?,urls?,maxControls?,maxTextBytes?,timeoutMs?}); maxControls/maxTextBytes
// are optional caller limits (absent or 0: no limit).
// Full (default) returns {ok,snapshot,controls,url,title}. Outline returns
// {ok,outline,controlCount,truncated,url,title,revision}: the page as indented text in
// reading order for a model, one line per control, heading, landmark and text (see
// outline_observation); interactive leaves out text, urls adds link targets and query
// keeps matching lines with their containers. Compact returns the controls as JSON
// with allowed actions plus separate non-actionable context.
// A snapshot the engine refuses because a frame is loading is read again within the deadline.
// Compact deltas return semantic changes and a CURRENT refIndex, or reset:true
// with controls when their page/scope/budget differs from the last compact call.
// A semantic match does not establish physical node identity or reuse old refs.
// Screenshot mode returns {ok,mimeType,base64,bytes}; other modes wrap their data.
// act({action,ref?,value?,key?,values?,event?,x?,y?,button?,deltaX?,deltaY?,steps?,
//      source?,target?,from?:{x,y},to?:{x,y},options?,expect?:waitCondition,
//      response?:full|outline|compact|delta|none,timeoutMs?}) or
// act({actions:[individualUIActions...],timeoutMs?}) executes known actions,
// stops on failure and observes once. No evaluate, selector or raw command action.
// wait({ref?,state?,text?,url?,changed?,timeoutMs?}) polls visible UI evidence.
// Both act/wait return a fresh observation if their one deadline permits, unless
// response:none explicitly skips it. That mode retains refs until another
// snapshot, navigation or page switch; detached nodes still fail in the backend.
// Coordinate drag interpolates 20 steps by default (any positive int); ref drag uses
// the native locator gesture. Mouse event:doubleclick sends clickCount:2.
// act result: {ok,delivered:true|false|null,execution:completed|partial|notSent|outcomeUnknown,
//              effect:unverified|confirmed|unconfirmed,completion:unverified,...}.
// delivered=null means admission/execution cannot be inferred from an exception.
// A sequence's delivered=false means the entire sequence was not delivered;
// consult its per-action results for already completed and skipped actions.
// A page that re-renders replaces the elements refs were bound to. When the engine reports that
// a ref's element is no longer in the page (which it does before sending any input), act reads
// the page again and, if exactly the same place on it (role, name, the named containers around
// it and its position among nodes that share those) is still there among as many lookalikes as
// before, acts on that element once and marks the result relocated:true. Otherwise it fails as
// before. Refs from the observation the agent holds stay usable through such a re-read.
// All tools default to 5000 ms, accept 1..30000 ms, and use one shared budget.
class SimpleAgent {
 public:
  explicit SimpleAgent(AgentDriver& driver) : driver_(driver) {}
  static Json tools();
  Json call(const std::string& tool, const Json& arguments = Json::object{});
  // Resolve a current short ref for another native driver operation. Borrowed
  // page identity is checked; callers must still serialize driver calls.
  Json target_ref(const std::string& alias) const;

 private:
  using Deadline = std::chrono::steady_clock::time_point;
  Json invoke(const std::string& tool, const Json& arguments, Deadline deadline);
  Json observe(const Json& arguments, Deadline deadline);
  Json action(const Json& arguments, Deadline deadline, bool observation = true,
              bool prepare_only = false);
  Json wait(const Json& arguments, Deadline deadline, bool observation = true);
  bool condition(const Json& arguments, Deadline deadline);
  Json resolve(const std::string& alias) const;
  void fresh(Json& result, Deadline deadline);
  // The arguments that observe the same part of the page as the last observation did.
  Json observed_scope() const;
  // Reads the page again and points each ref of the observation before it at the node holding the
  // same place now.
  void relocate(Deadline deadline);
  Json present(Json result, const Json& arguments);
  AgentDriver& driver_;
  std::uint64_t next_alias_ = 1;
  std::map<std::string, Json> refs_;
  // Every aliased node's place on the page, from the latest snapshot.
  std::vector<std::pair<std::string, NodeIdentity>> identities_;
  // Refs an agent still holds from before an internal re-read, and the refs that replaced them.
  std::map<std::string, std::string> forward_;
  Json baseline_;
  Json baseline_scope_ = Json::object{};
  Json compact_baseline_;
  Json compact_scope_;
  std::uint64_t revision_ = 0;
  int observed_page_ = 0;
};
}  // namespace suitecut
