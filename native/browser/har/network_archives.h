// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include "har/har_capture.h"

namespace suitecut {
// The HAR recordings of every context, and the pages and workers they read from.
class NativeNetworkArchives {
 public:
  using Dict = NativeHARCapture::Dict;
  using BodyFetch = NativeHARCapture::BodyFetch;
  using OwnerKind = NativeHARCapture::OwnerKind;
  NativeNetworkArchives(std::function<double()> now,
                        std::function<void(const std::string&)> failure)
      : recording_([](int, Dict) {}, [](int, const std::string&, const NativeHARCapture::Bytes&) {},
                   std::move(now), std::move(failure)) {}
  bool PageCreated(int context, const std::string& owner, const std::string& id, double wall) {
    return !closed_ && recording_.PageCreated(context, owner, id, wall);
  }
  bool PageTitle(int context, const std::string& owner, const std::string& title) {
    return !closed_ && recording_.PageTitle(context, owner, title);
  }
  bool PageLifecycle(int context, const std::string& owner, const std::string& phase,
                     double timestamp, double wall, const std::string& loader) {
    return !closed_ && recording_.PageLifecycle(context, owner, phase, timestamp, wall, loader);
  }
  bool Start(int context, const std::string& filter = "**") {
    return !closed_ && recording_.Start(context, filter);
  }
  void SealRecording(int context) { recording_.Seal(context); }
  void Stop(int context) { recording_.Stop(context); }
  Dict Export(int context) const { return recording_.Export(context); }
  bool Ready(int context) const { return recording_.Ready(context); }
  bool Active(int context) const { return !closed_ && recording_.Active(context); }
  bool Attach(int context, const std::string& owner, BodyFetch fetch,
              OwnerKind kind = OwnerKind::Page) {
    if (closed_ || owners_.contains(owner) || !fetch) return false;
    if (!recording_.Attach(context, owner, std::move(fetch), kind)) return false;
    owners_.insert(owner);
    return true;
  }
  void Detach(const std::string& owner) {
    owners_.erase(owner);
    recording_.Detach(owner);
  }
  void PrimaryObservation(int context, const std::string& owner, bool ready) {
    recording_.PrimaryObservation(context, owner, ready);
  }
  void ResponseBytes(int context, const std::string& owner, const std::string& method, Dict data,
                     const std::string& session) {
    recording_.ResponseBytes(context, owner, method, data, session);
  }
  bool OriginalRequest(int context, const std::string& owner, const std::string& session,
                       Dict raw) {
    return recording_.OriginalRequest(context, owner, session, raw);
  }
  bool Observe(int context, const std::string& owner, Dict event, double wall) {
    return recording_.Observe(context, owner, event, wall);
  }
  NativeHARCapture::PostPublication ReservePost(int context, const std::string& owner,
                                                const std::string& id) {
    if (closed_) return {};
    return recording_.ReservePost(context, owner, id);
  }
  std::set<uint64_t> RecordingBodies(const std::string& owner) const {
    return recording_.PendingBodies(owner);
  }
  bool RecordingBodies(const std::set<uint64_t>& scope) const {
    return recording_.PendingBodies(scope);
  }
  size_t recording_pending(int context) const { return recording_.pending(context); }
  size_t physical(int context) const { return recording_.physical(context); }
  size_t page_metadata_bytes() const { return recording_.page_metadata_bytes(); }
  size_t retained_bytes() const { return recording_.retained_bytes(); }
  bool NeedsTick() const { return recording_.NeedsTick(); }
  void Tick(double now) { recording_.Tick(now); }
  void Closed(int context) { recording_.Stop(context); }
  void Clear() {
    closed_ = true;
    owners_.clear();
    recording_.Clear();
  }

 private:
  NativeHARCapture recording_;
  std::set<std::string> owners_;
  bool closed_ = false;
};
}  // namespace suitecut
