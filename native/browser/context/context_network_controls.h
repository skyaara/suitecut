// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "include/cef_parser.h"

namespace suitecut {
// A native context journal contains genuine per-Source network metadata. Page
// creation announcements do not govern observation; initial popup requests can
// be journaled before its public page handshake.
class NativeContextNetworkControls {
 public:
  using Dict = CefRefPtr<CefDictionaryValue>;
  using Reply = std::function<void(bool, Dict, const std::string&)>;
  // A record and the JSON text it is published as.
  using Emit = std::function<void(Dict, const std::string&)>;
  // `publish` is false when no host reads network events (--suitecut-network-events=off):
  // nothing is recorded or emitted, and a wait says so.
  explicit NativeContextNetworkControls(Emit emit, bool publish = true)
      : emit_(std::move(emit)), publish_(publish) {}
  bool Observe(int context, int page, Dict network) {
    if (context < 1 || page < 1 || !network || !Allowed(network->GetString("event").ToString()) ||
        sequence_ == 9007199254740991ULL)
      return false;
    if (!publish_) return true;
    auto record = CefDictionaryValue::Create();
    record->SetInt("contextId", context);
    record->SetInt("pageId", page);
    record->SetDouble("sequence", static_cast<double>(sequence_ + 1));
    record->SetDictionary("network", network->Copy(false));
    return Append(context, record);
  }
  bool ObserveWorker(int context, Dict worker, Dict network) {
    if (context < 1 || !worker || !network || sequence_ == 9007199254740991ULL) return false;
    const auto event = network->GetString("event").ToString();
    const auto request = network->GetDictionary("request");
    const bool body_update =
        event == "requestupdated" && request && request->GetType("postDataBodyId") == VTYPE_STRING;
    // Private receipt metadata shares the ordered journal cursor but never
    // becomes a public lifecycle event or an admissible wait predicate.
    if (!Allowed(event) && !body_update) return false;
    const auto kind = worker->GetString("type").ToString();
    if (worker->GetType("id") != VTYPE_STRING || worker->GetString("id").empty() ||
        worker->GetType("url") != VTYPE_STRING ||
        (kind != "worker" && kind != "shared_worker" && kind != "service_worker"))
      return false;
    if (!publish_) return true;
    auto record = CefDictionaryValue::Create();
    record->SetInt("contextId", context);
    record->SetDictionary("worker", worker->Copy(false));
    record->SetDouble("sequence", double(sequence_ + 1));
    record->SetDictionary("network", network->Copy(false));
    return Append(context, record);
  }
  bool Wait(int owner, int context, const std::string& event, double after, double deadline,
            Reply reply) {
    if (!publish_ && reply) {
      reply(false, nullptr, "Network events are off (--suitecut-network-events=off)");
      return true;
    }
    if (owner < 1 || context < 1 || !Allowed(event) || !reply || !std::isfinite(after) ||
        after < 0 || std::floor(after) != after || after > static_cast<double>(sequence_) ||
        !std::isfinite(deadline) || deadline < 0 || waiters_.contains(owner))
      return false;
    Waiter waiter{context, event, after, deadline, std::move(reply)};
    // The journal is in sequence order: start at the first record past the cursor.
    const auto first = std::upper_bound(
        journal_.begin(), journal_.end(), after,
        [](double cursor, const Record& record) { return cursor < double(record.sequence); });
    for (auto record = first; record != journal_.end(); ++record)
      if (Matches(waiter, *record)) {
        waiter.reply(true, record->value->Copy(false), "");
        return true;
      }
    waiters_.emplace(owner, std::move(waiter));
    return true;
  }
  void Cancel(int owner) { waiters_.erase(owner); }
  void Tick(double now) {
    std::vector<Reply> expired;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
      if (it->second.deadline > 0 && now >= it->second.deadline) {
        expired.push_back(std::exchange(it->second.reply, nullptr));
        it = waiters_.erase(it);
      } else
        ++it;
    }
    for (auto& reply : expired)
      reply(false, nullptr, "Native context network event deadline exceeded");
  }
  void Closed(int context) {
    std::vector<Reply> closing;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
      if (it->second.context == context) {
        closing.push_back(std::exchange(it->second.reply, nullptr));
        it = waiters_.erase(it);
      } else
        ++it;
    }
    std::erase_if(journal_, [&](const Record& record) {
      if (record.context != context) return false;
      journal_bytes_ -= record.bytes;
      return true;
    });
    for (auto& reply : closing) reply(false, nullptr, "Native browser context is closed");
  }
  uint64_t sequence() const { return sequence_; }
  size_t waiters() const { return waiters_.size(); }
  size_t bytes() const { return journal_bytes_; }
  size_t records() const { return journal_.size(); }
  void Clear() {
    waiters_.clear();
    journal_.clear();
    journal_bytes_ = 0;
  }

 private:
  bool Append(int context, Dict value) {
    // Written once: the text is what is emitted and what the journal's size counts.
    auto wrapped = CefValue::Create();
    wrapped->SetDictionary(value);
    const auto json = CefWriteJSON(wrapped, JSON_WRITER_DEFAULT).ToString();
    journal_.push_back({value, json.size(), context, ++sequence_,
                        value->GetDictionary("network")->GetString("event").ToString()});
    const Record& record = journal_.back();
    journal_bytes_ += record.bytes;
    std::vector<Reply> completed;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
      if (Matches(it->second, record)) {
        completed.push_back(std::exchange(it->second.reply, nullptr));
        it = waiters_.erase(it);
      } else
        ++it;
    }
    emit_(value, json);
    for (auto& reply : completed) reply(true, value->Copy(false), "");
    return true;
  }
  // What a wait or a closing context reads is kept beside the value, so neither
  // asks CEF for it record by record.
  struct Record {
    Dict value;
    size_t bytes;
    int context;
    uint64_t sequence;
    std::string event;
  };
  struct Waiter {
    int context;
    std::string event;
    double after, deadline;
    Reply reply;
  };
  static bool Allowed(const std::string& event) {
    return event == "request" || event == "response" || event == "requestfinished" ||
           event == "requestfailed";
  }
  static bool Matches(const Waiter& waiter, const Record& record) {
    return record.context == waiter.context && double(record.sequence) > waiter.after &&
           record.event == waiter.event;
  }
  Emit emit_;
  const bool publish_;
  std::map<int, Waiter> waiters_;
  std::deque<Record> journal_;
  size_t journal_bytes_ = 0;
  uint64_t sequence_ = 0;
};
}  // namespace suitecut
