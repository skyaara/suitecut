// SPDX-License-Identifier: MIT
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace suitecut {

// What the reply to a failed command says beside its message, for a caller that has to decide what
// to do next: a stable code, what the action was still waiting for, whether its deadline ended it,
// and whether the page can have been changed by it.
//
// Only an action that Began here is ever said to have sent nothing. From then on each place that
// hands input to the page reports it with Sent, before it does; a script of the engine's own that
// may change the page itself (it fills a date, it selects an option) is InPage while it runs.
class ActionOutcomes {
 public:
  struct Failure {
    std::string code, waiting_for;
    bool timed_out = false, not_sent = false;
  };
  void Began(int id) { actions_.try_emplace(id); }
  void Sent(int id) {
    if (const auto found = actions_.find(id); found != actions_.end()) found->second.sent = true;
  }
  void InPage(int id, bool running) {
    if (const auto found = actions_.find(id); found != actions_.end())
      found->second.in_page = running;
  }
  // Whether such a script is running now, so that only its answer tells what became of the action.
  bool Undecided(int id) const {
    const auto found = actions_.find(id);
    return found != actions_.end() && !found->second.sent && found->second.in_page;
  }
  // The next failure of |id| has this code. A command that did not Begin can have one too.
  void Code(int id, std::string code) { codes_[id] = std::move(code); }
  Failure Failed(int id, const std::string& waiting_for, bool expired) const {
    Failure out;
    out.waiting_for = waiting_for;
    out.timed_out = expired;
    if (const auto code = codes_.find(id); code != codes_.end())
      out.code = code->second;
    else if (!waiting_for.empty())
      out.code = WaitCode(waiting_for);
    else if (expired)
      out.code = "timeout";
    const auto action = actions_.find(id);
    out.not_sent = action != actions_.end() && !action->second.sent && !action->second.in_page;
    return out;
  }
  void Forget(int id) {
    actions_.erase(id);
    codes_.erase(id);
  }
  void Clear() {
    actions_.clear();
    codes_.clear();
  }
  // The code of a wait the engine's own scripts named (page/dom.cc, input/form_controls.h).
  static std::string WaitCode(std::string_view waiting_for) {
    constexpr std::pair<std::string_view, const char*> codes[] = {
        {"element to receive pointer events", "covered"},
        {"element to be visible", "hidden"},
        {"element to be enabled", "disabled"},
        {"element to be inside the viewport", "offscreen"},
        {"element position to be stable", "moving"},
        {"element to be editable", "readOnly"},
        {"element to receive native text editing focus", "notFocusable"},
        {"element to be attached (the element this snapshot ref", "staleReference"},
        {"element to be attached", "notFound"},
        {"all specified options to be present", "optionMissing"},
        {"specified option to be present", "optionMissing"},
        {"option being selected is not enabled", "optionDisabled"},
    };
    for (const auto& [reason, code] : codes)
      if (waiting_for.starts_with(reason)) return code;
    return "timeout";
  }

 private:
  struct Action {
    bool sent = false, in_page = false;
  };
  std::map<int, Action> actions_;
  std::map<int, std::string> codes_;
};

}  // namespace suitecut
