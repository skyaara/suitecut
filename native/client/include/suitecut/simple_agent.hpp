// SPDX-License-Identifier: MIT
#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include "suitecut/agent_driver.hpp"
#include "suitecut/observation.hpp"
#include <utility>
#include <vector>

namespace suitecut {
// Three synchronous tools over the existing native driver. Borrows driver;
// host serializes calls and destroys this wrapper before its driver/browser.
// A ref names one element for as long as it is in the page: the same element has the same
// ref in every observation, a new element gets a new ref (the counter only goes up), and a
// ref whose element is gone is retired. Looking at one part of the page, or at another tab, retires
// no ref of the rest.
// Wherever a ref goes, a control's name does too, as the outline prints it: button "Save", or
// button "Open" in "EX-2" (see controls_named). It is looked for on the whole page as the page then
// is, so a sequence can act on what its earlier steps bring. The one control so named is taken, or
// the one whose name holds the given one, and then the result's matched says which it was. Several
// fail with the code ambiguous and none with notFound, each naming the candidates with their refs;
// nothing is sent.
// Browser acknowledgements and optional UI predicates are not task grades.
// observe({boxes?,depth?,frame?|framePath?,mode?:snapshot|frames|dialogs|screenshot,
//          options?:screenshotOptions,scope?:CSS,format?:full|outline|compact,query?,delta?,
//          interactive?,urls?,maxControls?,maxTextBytes?,timeoutMs?}); maxControls/maxTextBytes
// are optional caller limits (absent or 0: no limit).
// Full (default) returns {ok,snapshot,controls,url,title}. Outline returns
// {ok,outline,controlCount,truncated,url,title,revision}: the page as indented text in
// reading order for a model, one line per control, heading, landmark and text (see
// outline_observation); interactive leaves out text except around controls that read the same,
// urls adds link targets and query keeps matching lines with their containers.
// With delta:true (response:changes on act and wait) the reply is format:"changes": only the lines
// that are new ("+ ") or gone ("- ") since the outline last read in the same form, each under the
// unchanged lines it sits inside, with added/removed counts and how many
// lines are as last read (unchanged); what was read in other forms in between does not matter. When
// most of the page changed it is the whole outline and reset:true. previousUrl is present when the
// address changed. Compact returns the controls as JSON with allowed actions plus separate
// non-actionable context. A snapshot the engine refuses because a frame is loading is read again
// within the deadline. Compact deltas return semantic changes and a CURRENT refIndex, or reset:true
// with controls when their page/scope/budget differs from the last compact call. A compact delta
// matches nodes by meaning to describe a change; it gives no ref to a node. Screenshot mode returns
// {ok,mimeType,base64,bytes}; other modes wrap their data.
// A tab that closed itself gives way to the one that was active before it: the next observation is
// of the whole of that page, with closedPageId. An act before one sends nothing (pageClosed).
// act({action,ref?,value?,key?,values?,event?,x?,y?,button?,deltaX?,deltaY?,steps?,
//      source?,target?,from?:{x,y},to?:{x,y},options?,expect?:waitCondition,
//      response?:full|outline|changes|compact|delta|none,timeoutMs?}) or
// act({actions:[individualUIActions...],timeoutMs?}) executes known actions,
// stops on failure and observes once. A step can also be {action:"wait",...wait's condition} or
// {action:"snapshot",scope?,query?,interactive?,urls?,delta?,format?,...}, whose observation is in
// its result, or is the sequence's own when it is the last step. {action:"get",kind,ref?},
// {action:"read",...} and {action:"tabs",do?,pageId?,url?} give what the get, read and pages tools
// answer as the step's result. No evaluate, selector or raw
// command action. wait({ref?,state?,text?,url?,changed?,timeoutMs?}) polls visible UI evidence.
// Both act/wait return a fresh observation if their one deadline permits, unless
// response:none explicitly skips it, along with the wait for the page to take the input in.
// Detached nodes still fail in the backend.
// Coordinate drag interpolates 20 steps by default (any positive int); ref drag uses
// the native locator gesture. Mouse event:doubleclick sends clickCount:2.
// act result: {ok,delivered:true|false|null,execution:completed|partial|notSent|outcomeUnknown,
//              effect:unverified|confirmed|unconfirmed,completion:unverified,...}.
// What the page did with an action is reported beside it: requests, those the action started that
// changed something or failed ("POST /api/events 200"); unsettled, those still without an answer
// when the observation was taken; and field, whether a filled field kept its value or what it has
// now (only the length for a password, card number or code).
// error.code says why an action failed (covered, disabled, staleReference, ...), error.waitingFor
// what it waited for, and error.recovery what to do about it.
// delivered=null means admission/execution cannot be inferred from an exception. A failure
// before any input was sent (the engine says when that is certain) is notSent, so the action can
// be repeated; so is one refused because a dialog is open (error.code dialogOpen, with dialogs).
// A sequence's delivered=false means the entire sequence was not delivered;
// consult its per-action results for already completed and skipped actions.
// A page that re-renders builds new elements for the same controls. An element that takes the
// place of one that left (the same role and name inside the same author-named containers, with
// no lookalike there before or after, in the same document) takes over its ref. When the
// engine reports that a ref's element is no longer in the page, which it does before sending
// any input, act reads the page again and, if the ref was taken over, acts on that element
// once and marks the result relocated:true. Otherwise it fails and the agent chooses again.
// All tools default to 5000 ms, accept 1..300000 ms, and use one shared budget. Typing goes a key
// at a time, so an act that types gets more by default, for the length of its text.
class SimpleAgent {
 public:
  explicit SimpleAgent(AgentDriver& driver) : driver_(driver) {}
  static Json tools();
  Json call(const std::string& tool, const Json& arguments = Json::object{});
  // The time a call without a timeoutMs gets.
  static Timeout default_timeout(const std::string& tool, const Json& arguments);
  // Resolve a current short ref for another native driver operation. Borrowed
  // page identity is checked; callers must still serialize driver calls.
  Json target_ref(const std::string& alias);
  // Whether a ref given to a driver tool is one for target_ref: a short ref or a control's name,
  // and not the engine's own name for an element (native_g1_doc_0).
  static bool short_target(const std::string& ref);
  // Whose reading the changes in a reply are measured against. A script that calls the tools reads
  // the page itself, and the agent that wrote it never sees what it read: a host switches before
  // the script and again after it, so each is told what changed since its own last look.
  void switch_reader();
  // Whether the current reader has asked to see the page (observe, or a sequence's snapshot) and
  // was given its outline. A page only ever shown after an action may have been read by nobody: a
  // host's own open, or a session another agent began.
  bool looked() const { return reader_.looked; }
  // Who answers a sequence's tabs step. Unset, it is the driver's pages tool. A host that keeps
  // that tool from its agents sets this, so a step can do no more with tabs than the host lets a
  // call do. It is given the step as the pages tool would get it, once to check it before
  // anything is sent (check_only, the answer is dropped) and once to carry it out.
  using Tabs = std::function<Json(const Json& request, bool check_only)>;
  void set_tabs(Tabs tabs) { tabs_ = std::move(tabs); }

 private:
  using Deadline = std::chrono::steady_clock::time_point;
  Json invoke(const std::string& tool, const Json& arguments, Deadline deadline);
  Json observe(const Json& arguments, Deadline deadline);
  Json observe_page(const Json& arguments, Deadline deadline);
  // Whether the page this was meant for has closed itself, which |out| then says: input meant for
  // one page never goes to another.
  bool page_gone(Json& out);
  Json action(const Json& arguments, Deadline deadline, bool observation = true,
              bool prepare_only = false, bool later = false);
  Json wait(const Json& arguments, Deadline deadline, bool observation = true);
  bool condition(const Json& arguments, Deadline deadline);
  // Reports in `out` whether a filled field kept what it was given.
  void kept(Json& out, const Json& target, const std::string& wanted, bool whole,
            Deadline deadline);
  // The active page's dialogs that wait for an answer.
  Json::array dialogs(Deadline deadline);
  // Why the page could not be read. Where an open dialog has stopped it, that is the reason, and
  // the dialog goes into |out|.
  Json unread(Json& out, const std::string& code, const std::string& message, Deadline deadline);
  Json resolve(const std::string& alias) const;
  // The same for a ref or a name that may not be on the page yet: only a wrong form is refused.
  void vet(const std::string& ref, bool later = false) const;
  // The ref of the one control a name points at for `action`, once the page has it. Throws Unfound.
  std::string choose(const std::string& name, const std::string& action, Deadline deadline);
  // Reads the whole page for its refs, leaving what the reader last looked at as it is.
  Json survey(Deadline deadline);
  void on_page(int page);
  void look(const Json& form);
  void fresh(Json& result, Deadline deadline);
  void fresh(Json& result, Deadline deadline, const Json& scope);
  // A sequence's snapshot or wait.
  Json step(const Json& arguments, Deadline deadline, bool prepare_only, bool later = false);
  // Takes out of observe's arguments what only shapes the reply, and returns it for present.
  Json observation_form(Json& arguments, bool remember);
  // Before and after input that an observation follows: see settle in the source.
  void arm(Deadline deadline);
  void settle(bool link, Deadline deadline, Json& result);
  void quiet(bool link, Deadline deadline, bool again = false);
  // How many elements a scope's selector matches now.
  int matches(const Json& scope, Deadline deadline);
  // The part of the page last looked at, or all of it once that part is gone: a dialog that
  // closed, a panel that was replaced, another page. As a snapshot takes it, and as observe does.
  Json standing_scope(Deadline deadline);
  Json observed_scope(Deadline deadline);
  Json present(Json result, const Json& arguments);
  AgentDriver& driver_;
  Tabs tabs_;
  std::uint64_t next_alias_ = 1;
  // What is known of one page's elements.
  struct Refs {
    std::map<std::string, Json> targets;
    // The ref given to each element the engine named, each ref's place on the page, and the part of
    // the page it was last read in.
    std::map<std::string, std::string> bound;
    std::map<std::string, NodeIdentity> placed;
    std::map<std::string, std::string> part;
    // Refs of links that lead to another address: a click on one is given time to get there.
    std::set<std::string> links;
    std::string url;
  };
  Refs refs_;
  std::map<int, Refs> other_pages_;
  // What the last named control was, when its name was not the whole of what was asked for.
  std::string matched_;
  std::string clicked_;  // The ref the last action was given or chose.
  // What a reader of the page has read so far.
  struct Reader {
    std::map<std::string, std::string> shown;  // The outline last read in each form.
    std::string last;                          // The form read last.
    std::string url;                           // The address it was read at.
    // The options an observation asked for, which the outlines after actions keep.
    Json options = Json::object{};
    // The snapshot last taken, for wait's changed, and the part of the page it covers.
    Json baseline;
    Json scope = Json::object{};
    int page = 0;
    bool looked = false;
  };
  Reader reader_, other_reader_;
  Json step_form_ = Json::object{};  // How a sequence's snapshot reads unless it says.
  bool presented_ = false;           // The result's observation is already in its reply's form.
  Json compact_baseline_;
  Json compact_scope_;
  std::uint64_t revision_ = 0;
  int observed_page_ = 0;
  // The engine's watch of the requests an action starts; 0 when there is none.
  std::int64_t watch_ = 0;
};
}  // namespace suitecut
