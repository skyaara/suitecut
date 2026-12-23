// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <cstdint>
#include <utility>
#include <vector>
#include <deque>
#include "include/cef_jsdialog_handler.h"
#include "include/cef_values.h"

// UI-thread-only ownership of CEF dialog callbacks. The embedder's
// single deadline pump also expires unanswered dialogs; navigation resets them.
class SuiteCutDialogControls {
 public:
  using Dict = CefRefPtr<CefDictionaryValue>;
  using Emit = std::function<void(Dict)>;
  using Decision = std::function<void(bool)>;
  // `held`: dialogs wait for an answer from the start (--suitecut-dialogs=hold) and keep
  // waiting whether or not anyone subscribes, so a program that only asks what is open
  // (List) can answer them.
  // `ends`: a held dialog also ends the commands that wait for the page (Stops). Without it they
  // go on once it is answered, as a program that answers from another thread expects.
  explicit SuiteCutDialogControls(Emit emit, bool held = false, bool ends = false)
      : emit_(std::move(emit)), held_(held), ends_(held && ends), subscribed_(held) {}
  void Subscribe(bool enabled) {
    asked_ = enabled;
    subscribed_ = enabled || held_;
    if (!subscribed_) Clear(true);
  }
  bool Show(const std::string& type, const std::string& url, const std::string& message,
            const std::string& default_value, CefRefPtr<CefJSDialogCallback> callback, double now,
            Decision decision = {}) {
    // Leaving a page is not a question for whoever happens to list dialogs later: a held
    // beforeunload would stop the very navigation that asked for it. Only a client that
    // subscribed, and so answers as the dialog opens, gets it.
    if (!subscribed_ || (type == "beforeunload" && !asked_)) return false;
    const auto id = std::to_string(++sequence_);
    auto event = CefDictionaryValue::Create();
    event->SetString("id", id);
    event->SetString("type", type);
    event->SetString("url", url);
    event->SetString("message", message);
    event->SetString("defaultValue", default_value);
    event->SetString("state", "opened");
    pending_.emplace(id, Pending{callback, now + 30000, event, std::move(decision)});
    emit_(event);
    return true;
  }
  bool Answer(const std::string& id, bool accept, const std::string& prompt, std::string& error) {
    const auto found = pending_.find(id);
    if (found == pending_.end()) {
      error = "Dialog is already handled or was canceled";
      return false;
    }
    auto callback = found->second.callback;
    auto decision = std::move(found->second.decision);
    closing_.push_back(found->second.info);
    pending_.erase(found);
    if (decision) decision(accept);
    callback->Continue(accept, prompt);
    return true;
  }
  // The dialogs waiting for an answer, oldest first.
  CefRefPtr<CefListValue> List() const {
    std::vector<std::pair<uint64_t, Dict>> waiting;
    for (const auto& [id, state] : pending_) waiting.emplace_back(std::stoull(id), state.info);
    std::sort(waiting.begin(), waiting.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    auto list = CefListValue::Create();
    for (const auto& [number, info] : waiting) {
      (void)number;
      list->SetDictionary(list->GetSize(), info->Copy(false));
    }
    return list;
  }
  // Answers the dialog that has waited longest. Without `prompt`, an accepted prompt gets the
  // text the page offered, as it would from a person who presses OK.
  bool AnswerOldest(bool accept, const std::string* prompt, std::string& error) {
    const auto oldest = std::min_element(
        pending_.begin(), pending_.end(),
        [](const auto& a, const auto& b) { return std::stoull(a.first) < std::stoull(b.first); });
    if (oldest == pending_.end()) {
      error = "No dialog is open";
      return false;
    }
    return Answer(oldest->first, accept,
                  prompt ? *prompt : oldest->second.info->GetString("defaultValue").ToString(),
                  error);
  }
  void Closed() {
    if (closing_.empty()) return;
    auto info = closing_.front();
    closing_.pop_front();
    info->SetString("state", "closed");
    emit_(info);
  }
  void Tick(double now) {
    std::vector<Pending> expired;
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (now >= it->second.deadline) {
        closing_.push_back(it->second.info);
        expired.push_back(std::move(it->second));
        it = pending_.erase(it);
      } else
        ++it;
    }
    for (const auto& state : expired) {
      if (state.decision) state.decision(false);
      state.callback->Continue(false, CefString());
    }
  }
  void Clear(bool answer = false) {
    auto pending = std::move(pending_);
    pending_.clear();
    closing_.clear();
    for (const auto& [id, state] : pending) {
      if (state.decision) state.decision(false);
      if (answer) state.callback->Continue(false, CefString());
    }
  }
  // A CEF reset (navigation) as Clear(), but each dropped dialog is
  // reported closed, so a window showing it as a prompt can take it down.
  void Reset() {
    auto pending = std::move(pending_);
    pending_.clear();
    auto closing = std::move(closing_);
    closing_.clear();
    for (auto& [id, state] : pending) {
      if (state.decision) state.decision(false);
      closing.push_back(state.info);
    }
    for (auto& info : closing) {
      info->SetString("state", "closed");
      info->SetString("reason", "reset");
      emit_(info);
    }
  }
  size_t Size() const { return pending_.size(); }
  // Whether an open dialog ends what waits for the page. A client that subscribed answers it as
  // it opens, while the command that opened it still runs.
  bool Stops() const { return ends_ && !asked_ && !pending_.empty(); }
  bool AcceptedWorkReady() const noexcept { return pending_.empty() && closing_.empty(); }

 private:
  struct Pending {
    CefRefPtr<CefJSDialogCallback> callback;
    double deadline;
    Dict info;
    Decision decision;
  };
  Emit emit_;
  const bool held_ = false, ends_ = false;
  bool subscribed_ = false;
  // A client subscribed by itself, as opposed to dialogs merely being held.
  bool asked_ = false;
  uint64_t sequence_ = 0;
  std::map<std::string, Pending> pending_;
  std::deque<Dict> closing_;
};
