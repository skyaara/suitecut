// SPDX-License-Identifier: MIT
#pragma once
#include "protocol/values.h"
#include "work/command_credits.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>
namespace suitecut::browser {
struct Packet {
  std::string header;
  std::vector<uint8_t> data;
  bool reply_credit = false;
  bool event = false;
};

// Never block a CEF callback on the client or an encoder. Pending frames are replaced
// per page and served in arrival order. No packet, reply or queue has a size
// cap; TryEvent only delays producers while unread events are backed up.
class Writer {
 public:
  explicit Writer(int output);
  ~Writer();
  void Stop();
  bool ReserveReply(const std::atomic<bool>& canceled);
  void ReleaseReply();
  void WakeReaders();
  void DropPage(int page);
  void Send(Dict header, std::vector<uint8_t> data = {}, bool reply_credit = false);
  // Network binary publication applies backpressure without discarding data.
  bool TryEvent(Dict header, std::vector<uint8_t> data);
  void Reply(int id, bool ok, const std::string& error = "", std::vector<uint8_t> data = {},
             Dict navigation = nullptr, Dict failure = nullptr);
  void Error(const char* message);

 private:
  void Run();
  std::mutex mutex_;
  int output_;
  std::condition_variable cv_;
  std::deque<Packet> control_, audio_;
  std::map<int, Packet> frames_;
  std::deque<int> frame_order_;
  std::map<int, uint64_t> dropped_;
  // Backpressure thresholds only: past them TryEvent asks its producer to retry
  // later. Nothing is dropped or failed, and an event is always accepted once
  // the unread backlog has drained, whatever its size.
  static constexpr size_t kEventBackpressure = 65536, kEventBackpressureBytes = 64 * 1048576;
  size_t event_count_ = 0, event_bytes_ = 0;
  std::atomic<bool> stopping_{false};
  SuiteCutCommandCredits reply_credits_{128};
  std::thread thread_;
};

}  // namespace suitecut::browser
