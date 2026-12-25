// SPDX-License-Identifier: MIT
#include "protocol/writer.h"
#include "work/packet_write.h"
#include "include/cef_parser.h"
#include <algorithm>
#include <fcntl.h>
#include <unistd.h>
namespace suitecut::browser {
Writer::Writer(int output) : output_(output) {
  fcntl(output_, F_SETFL, fcntl(output_, F_GETFL) | O_NONBLOCK);
  thread_ = std::thread([this] { Run(); });
}

Writer::~Writer() {
  Stop();
  close(output_);
}

auto Writer::Stop() -> void {
  // Set under the mutex the writer thread waits with, so the flag cannot change
  // between its check and its sleep and leave the wake-up unheard.
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  reply_credits_.Stop();
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

auto Writer::ReserveReply(const std::atomic<bool>& canceled) -> bool {
  return reply_credits_.Reserve(canceled);
}

auto Writer::ReleaseReply() -> void { reply_credits_.Release(); }

auto Writer::WakeReaders() -> void { reply_credits_.Wake(); }

auto Writer::DropPage(int page) -> void {
  std::lock_guard lock(mutex_);
  frames_.erase(page);
  std::erase(frame_order_, page);
  dropped_.erase(page);
  std::erase_if(audio_, [page](Packet& packet) {
    auto parsed = CefParseJSON(packet.header, JSON_PARSER_RFC);
    return parsed && parsed->GetDictionary()->GetInt("pageId") == page;
  });
}

auto Writer::Send(Dict header, std::vector<uint8_t> data, bool reply_credit) -> void {
  SetByteCount(header, "bytes", data.size());
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  const auto type = header->GetString("type").ToString();
  if (type == "frame") {
    const int page = header->GetInt("pageId");
    if (const auto found = frames_.find(page); found != frames_.end()) {
      ++dropped_[page];
      frames_.erase(found);
    } else
      frame_order_.push_back(page);
    header->SetDouble("dropped", static_cast<double>(dropped_[page]));
    frames_[page] = {Json(header), std::move(data)};
  } else if (type == "audio") {
    audio_.push_back({Json(header), std::move(data)});
  } else {
    auto json = Json(header);
    if (!reply_credit) {
      // Events queue whole however long the host takes to read them.
      ++event_count_;
      event_bytes_ += json.size() + data.size();
    }
    control_.push_back({std::move(json), std::move(data), reply_credit, !reply_credit});
  }
  cv_.notify_one();
}

auto Writer::TryEvent(Dict header, std::vector<uint8_t> data) -> bool {
  SetByteCount(header, "bytes", data.size());
  auto json = Json(header);
  std::lock_guard lock(mutex_);
  const auto bytes = json.size() + data.size();
  // Backpressure only: delay this producer while other unread events are
  // backed up past the thresholds. An empty backlog takes any size.
  if (stopping_ || (event_count_ && (event_count_ >= kEventBackpressure ||
                                     event_bytes_ >= kEventBackpressureBytes ||
                                     bytes > kEventBackpressureBytes - event_bytes_)))
    return false;
  ++event_count_;
  event_bytes_ += bytes;
  control_.push_back({std::move(json), std::move(data), false, true});
  cv_.notify_one();
  return true;
}

auto Writer::Reply(int id, bool ok, const std::string& error, std::vector<uint8_t> data,
                   Dict navigation, Dict failure) -> void {
  auto header = Header("response");
  header->SetInt("id", id);
  header->SetBool("ok", ok);
  if (navigation) header->SetDictionary("navigation", navigation);
  if (!error.empty()) header->SetString("error", error);
  if (failure && failure->GetSize()) header->SetDictionary("failure", failure);
  Send(header, std::move(data), true);
}

auto Writer::Error(const char* message) -> void {
  auto header = Header("error");
  header->SetString("error", message);
  Send(header);
}

auto Writer::Run() -> void {
  while (!stopping_) {
    Packet packet;
    {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [this] {
        return stopping_ || !control_.empty() || !audio_.empty() || !frames_.empty();
      });
      if (stopping_) break;
      if (!control_.empty()) {
        packet = std::move(control_.front());
        control_.pop_front();
        if (packet.event) {
          --event_count_;
          event_bytes_ -= packet.header.size() + packet.data.size();
        }
      } else if (!audio_.empty()) {
        packet = std::move(audio_.front());
        audio_.pop_front();
      } else {
        const int page = frame_order_.front();
        frame_order_.pop_front();
        packet = std::move(frames_.at(page));
        frames_.erase(page);
      }
    }
    if (!suitecut::WriteNativePacket(output_, packet.header, packet.data, stopping_)) {
      // The output is gone and nothing more can be written. Stop taking packets
      // and release the command reader, which otherwise waits for reply credits
      // that only this thread returns.
      {
        std::lock_guard lock(mutex_);
        stopping_ = true;
      }
      reply_credits_.Stop();
      break;
    }
    if (packet.reply_credit) reply_credits_.Release();
  }
}

}  // namespace suitecut::browser
