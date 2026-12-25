// SPDX-License-Identifier: MIT
#include "trace/trace_controls.h"
#include "work/accepted_task_work.h"
#include "trace/trace_raw_files.h"
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <limits>
#include <thread>
#include <mutex>
#include <exception>
#include <utility>
#include "include/cef_parser.h"
#include "include/cef_task.h"
namespace suitecut {
namespace {
// Preserve the platform failure, including a stable POSIX name where
// the standard error condition provides one. No path existence guess replaces it.
std::string TraceFileError(const std::error_code& code) {
  const char* name = nullptr;
  for (const auto& [condition, label] : std::initializer_list<std::pair<std::errc, const char*>>{
           {std::errc::no_such_file_or_directory, "ENOENT"},
           {std::errc::not_a_directory, "ENOTDIR"},
           {std::errc::file_exists, "EEXIST"},
           {std::errc::permission_denied, "EACCES"},
           {std::errc::operation_not_permitted, "EPERM"},
           {std::errc::read_only_file_system, "EROFS"},
           {std::errc::no_space_on_device, "ENOSPC"},
           {std::errc::is_a_directory, "EISDIR"},
           {std::errc::too_many_files_open, "EMFILE"},
           {std::errc::filename_too_long, "ENAMETOOLONG"}})
    if (code == std::make_error_condition(condition)) {
      name = label;
      break;
    }
  return (name ? std::string(name) : std::string(code.category().name())) + " (" + code.message() +
         ", code " + std::to_string(code.value()) + ")";
}
// Resolves a requested artifact path. Its directory must exist and take a new
// file; a stop checks this before it gives up the recording to be saved there.
bool TraceArtifactPath(const std::string& requested, std::string& path, std::string& error) {
  std::error_code code;
  const auto absolute = std::filesystem::absolute(requested, code);
  const auto parent =
      code ? std::filesystem::path{} : std::filesystem::canonical(absolute.parent_path(), code);
  if (code) {
    error = "Native trace artifact directory resolution failed: " + TraceFileError(code);
    return false;
  }
  if (absolute.filename().empty()) {
    error = "Invalid native trace artifact filename";
    return false;
  }
  if (!std::filesystem::is_directory(parent, code) && !code)
    code = std::make_error_code(std::errc::not_a_directory);
  if (!code && access(parent.c_str(), W_OK | X_OK) != 0)
    code = std::error_code(errno, std::generic_category());
  if (code) {
    error = "Could not create native trace artifact: " + TraceFileError(code);
    return false;
  }
  path = (parent / absolute.filename()).string();
  return true;
}
class TraceTask : public CefTask {
 public:
  explicit TraceTask(std::function<void()> fn) : fn_(std::move(fn)) {}
  void Execute() override {
    const suitecut::AcceptedTaskFrame native_frame(native_work_);
    fn_();
  }

 private:
  suitecut::AcceptedTaskReceipt native_work_;
  std::function<void()> fn_;
  IMPLEMENT_REFCOUNTING(TraceTask);
};
std::string JSON(CefRefPtr<CefDictionaryValue> dict) {
  auto value = CefValue::Create();
  value->SetDictionary(dict->Copy(false));
  return CefWriteJSON(value, JSON_WRITER_DEFAULT);
}
CefRefPtr<CefDictionaryValue> Scope(TraceJournal::Lease lease) {
  auto result = CefDictionaryValue::Create();
  result->SetDouble("session", double(lease.session));
  result->SetDouble("chunk", double(lease.chunk));
  return result;
}
bool Boolean(CefRefPtr<CefDictionaryValue> config, const char* key, bool& value) {
  if (!config->HasKey(key)) return true;
  if (config->GetType(key) != VTYPE_BOOL) return false;
  value = config->GetBool(key);
  return true;
}
}  // namespace
struct TraceControls::Pending {
  NativeLocatorHandlerAsyncWork handler_receipt;
  size_t bytes = 0;
  int context;
  uint64_t generation;
  double deadline;
  Reply reply;
  std::string path, raw_directory, raw_name;
  std::vector<std::string> paths;
  std::atomic_bool canceled = false, completed = false;
  bool ok = false;
  std::string error;
  std::thread worker;
  ~Pending() {
    if (worker.joinable()) {
      if (worker.get_id() == std::this_thread::get_id())
        worker.detach();
      else
        worker.join();
    }
  }
};
TraceControls::TraceControls(Hooks hooks) : hooks_(std::move(hooks)) {
  if (!hooks_.raw_directory.empty()) {
    TraceLiveRaw::Hooks live;
    live.directory = hooks_.raw_directory;
    live.now = hooks_.now;
    live.background = hooks_.background;
    live.post = hooks_.post;
    live.wake = hooks_.wake;
    live.snapshot = [this](auto lease, TraceArchive& archive, std::string& error) {
      return journal_.Snapshot(lease, archive, error);
    };
    live.error = [this](auto lease, const std::string& error) {
      if (SessionCurrent(lease)) Error(lease.context, error);
    };
    live.settled = hooks_.settled_context;
    live_ = std::make_shared<TraceLiveRaw>(std::move(live));
  }
}
TraceControls::~TraceControls() { Clear(); }
const TraceJournal::Options* TraceControls::Configuration(int context) const {
  return journal_.Configuration(context);
}
TraceJournal::Lease TraceControls::CaptureLease(int context) const {
  return stopping_.contains(context) ? TraceJournal::Lease{} : journal_.Current(context);
}
void TraceControls::Error(int context, const std::string& error) {
  if (!error.empty()) errors_.try_emplace(context, error);
}
void TraceControls::Before(int context, uint64_t call, Dict info) {
  if (stopping_.contains(context)) return;
  if (!call || call > 9007199254740991ULL) {
    Error(context, "Native trace action identity exceeded");
    return;
  }
  next_group_ = std::max(next_group_, call);
  const auto lease = journal_.Current(context);
  if (!lease.context) return;
  std::string error;
  if (journal_.Before(lease, call, JSON(info), error)) {
    calls_[call] = lease;
    RecordStack(lease, call, info);
    Dirty(context);
  } else
    Error(context, error);
}
void TraceControls::RecordStack(TraceJournal::Lease lease, uint64_t call, Dict info) {
  const int context = lease.context;
  std::string error;
  auto stack = info->GetList("stack");
  if (stack) {
    std::vector<TraceJournal::StackFrame> frames;
    bool valid = true;
    for (size_t i = 0; i < stack->GetSize() && valid; ++i) {
      auto frame = stack->GetDictionary(i);
      valid = frame && frame->GetType("file") == VTYPE_STRING &&
              frame->GetType("line") == VTYPE_INT && frame->GetType("column") == VTYPE_INT;
      if (valid)
        frames.push_back({frame->GetString("file").ToString(),
                          frame->GetString("function").ToString(), frame->GetInt("line"),
                          frame->GetInt("column")});
    }
    if (!valid || !journal_.Stack(lease, call, frames, error))
      Error(context, error.empty() ? "Invalid native trace stack" : error);
    else if (Configuration(context)->sources && hooks_.source)
      for (const auto& frame : frames) hooks_.source(lease, frame.file);
  }
}
void TraceControls::After(int context, uint64_t call, Dict info) {
  const auto found = calls_.find(call);
  if (found == calls_.end() || found->second.context != context) return;
  const auto lease = found->second;
  calls_.erase(found);
  std::string error;
  if (!journal_.After(lease, call, JSON(info), error))
    Error(context, error);
  else
    Dirty(context);
}
void TraceControls::Captured(TraceJournal::Lease lease, Dict event, const std::string& file,
                             std::vector<uint8_t> bytes) {
  if (!journal_.Current(lease)) return;
  std::string error;
  if (!file.empty() && !journal_.Resource(lease.context, file, std::move(bytes), false, error)) {
    Error(lease.context, error);
    return;
  }
  if (!journal_.Event(lease, JSON(event), error))
    Error(lease.context, error);
  else
    Dirty(lease.context);
}
void TraceControls::DOMCaptured(TraceJournal::Lease lease, const std::string& event) {
  if (!journal_.Current(lease)) return;
  std::string error;
  if (!journal_.Event(lease, event, error))
    Error(lease.context, error);
  else
    Dirty(lease.context);
}
void TraceControls::WebSocketCaptured(TraceJournal::Lease lease, const std::string& event) {
  std::string error;
  if (journal_.WebSocket(lease, event, error))
    Dirty(lease.context);
  else if (!error.empty())
    Error(lease.context, error);
}
void TraceControls::Network(int context, Dict resource) {
  std::string error;
  if (!journal_.Network(context, JSON(resource), error))
    Error(context, error);
  else
    Dirty(context);
}
bool TraceControls::Resource(int context, const std::string& name, std::vector<uint8_t> bytes) {
  std::string error;
  const bool result = journal_.Resource(context, name, std::move(bytes), true, error);
  if (!result)
    Error(context, error);
  else
    Dirty(context);
  return result;
}
void TraceControls::EndGroups(int context) {
  const auto lease = journal_.Current(context);
  const auto groups = journal_.Groups(lease);
  for (auto it = groups.rbegin(); it != groups.rend(); ++it) {
    auto event = CefDictionaryValue::Create();
    event->SetString("type", "after");
    event->SetString("callId", "call@" + std::to_string(*it));
    event->SetDouble("endTime", hooks_.now());
    std::string error;
    if (!journal_.GroupEnd(lease, JSON(event), error))
      Error(context, error);
    else
      Dirty(context);
  }
}
void TraceControls::Handle(int owner, int context, Dict config, double deadline, Reply reply) {
  if (!reply) return;
  if (owner < 1 || context < 1 || !config || !std::isfinite(deadline) || deadline < 0 ||
      (deadline > 0 && hooks_.now() >= deadline)) {
    reply(false, nullptr, "Invalid or expired native trace operation");
    return;
  }
  const auto action = config->GetString("action").ToString();
  if (stopping_.contains(context)) {
    if (action == "group" || action == "groupEnd")
      reply(true, nullptr, "");
    else
      reply(false, nullptr, "Native tracing is already stopping");
    return;
  }
  std::string error;
  TraceArchive archive;
  if (action == "groupEnd") {
    const auto lease = journal_.Current(context);
    const auto groups = journal_.Groups(lease);
    if (!groups.empty()) {
      auto event = CefDictionaryValue::Create();
      event->SetString("type", "after");
      event->SetString("callId", "call@" + std::to_string(groups.back()));
      event->SetDouble("endTime", hooks_.now());
      if (!journal_.GroupEnd(lease, JSON(event), error)) {
        Error(context, error);
        reply(false, nullptr, error);
        return;
      }
      Dirty(context);
    }
    reply(true, nullptr, "");
    return;
  }
  if (action == "group") {
    const auto lease = journal_.Current(context);
    if (!lease.context) {
      reply(true, nullptr, "");
      return;
    }
    if (config->GetType("name") != VTYPE_STRING || next_group_ >= 9007199254740991ULL) {
      reply(false, nullptr, "Invalid native trace group");
      return;
    }
    const uint64_t call = NextCall();
    auto before = CefDictionaryValue::Create();
    before->SetString("type", "before");
    before->SetString("callId", "call@" + std::to_string(call));
    before->SetString("class", "Tracing");
    before->SetString("method", "tracingGroup");
    before->SetString("title", config->GetString("name"));
    before->SetDouble("startTime", hooks_.now());
    before->SetDictionary("params", CefDictionaryValue::Create());
    if (config->GetType("location") == VTYPE_DICTIONARY) {
      auto location = config->GetDictionary("location");
      if (location->GetType("file") != VTYPE_STRING || location->GetString("file").empty() ||
          (location->HasKey("line") &&
           (location->GetType("line") != VTYPE_INT || location->GetInt("line") < 1)) ||
          (location->HasKey("column") &&
           (location->GetType("column") != VTYPE_INT || location->GetInt("column") < 1))) {
        reply(false, nullptr, "Invalid native trace group location");
        return;
      }
      auto stack = CefListValue::Create();
      auto frame = location->Copy(false);
      frame->SetString("function", "");
      if (!frame->HasKey("line")) frame->SetInt("line", 0);
      if (!frame->HasKey("column")) frame->SetInt("column", 0);
      stack->SetDictionary(0, frame);
      before->SetList("stack", stack);
    } else if (config->GetType("traceStack") == VTYPE_LIST)
      before->SetList("stack", config->GetList("traceStack")->Copy());
    const bool grouped = journal_.Group(lease, call, JSON(before), error);
    if (grouped) {
      RecordStack(lease, call, before);
      Dirty(context);
    }
    reply(grouped, nullptr, error);
    return;
  }
  if (action == "startChunk" && live_ && live_->Has(context)) {
    for (const auto* key : {"name", "title"})
      if (config->HasKey(key) && (config->GetType(key) != VTYPE_STRING ||
                                  (std::string(key) == "name" &&
                                   !TraceRawFiles::ValidName(config->GetString(key).ToString())))) {
        reply(false, nullptr, "Invalid native trace name or title");
        return;
      }
    if (!hooks_.context_options(context)) {
      reply(false, nullptr, "Native browser context is closed");
      return;
    }

    if (live_->Busy(context) || (hooks_.pending_capture && hooks_.pending_capture(context))) {
      if (terminal_.contains(owner)) {
        reply(false, nullptr, "Native trace stop is already pending for this owner");
        return;
      }
      const auto ending = journal_.SessionLease(context);
      if (hooks_.seal_session) hooks_.seal_session(ending);
      terminal_.emplace(owner, Terminal{context, config->Copy(false), deadline, std::move(reply)});
      stopping_.insert(context);
      if (live_) live_->Pause(context);
      if (hooks_.wake) hooks_.wake();
      return;
    }
    EndGroups(context);
    const auto name = chunk_names_[context];
    auto state = live_->Take(context);
    if (!journal_.StopChunk(context, archive, true, error)) {
      reply(false, nullptr, error);
      return;
    }
    stopping_.insert(context);
    Save(
        owner, context, deadline, std::move(archive), "", name,
        [weak = weak_from_this(), owner, context, config = config->Copy(false), deadline,
         reply = std::move(reply)](bool ok, Dict, const std::string& error) mutable {
          if (auto self = weak.lock()) {
            self->stopping_.erase(context);
            if (ok)
              self->Handle(owner, context, std::move(config), deadline, std::move(reply));
            else if (reply)
              reply(false, nullptr, error);
          }
        },
        std::move(state));
    return;
  }
  if (action == "start" || action == "startChunk") {
    auto context_event = hooks_.context_options(context);
    if (!context_event) {
      reply(false, nullptr, "Native browser context is closed");
      return;
    }
    context_event = context_event->Copy(false);
    context_event->SetString("type", "context-options");
    for (const auto* key : {"name", "title"})
      if (config->HasKey(key)) {
        if (config->GetType(key) != VTYPE_STRING) {
          reply(false, nullptr, "Invalid native trace name or title");
          return;
        }
        context_event->SetString(key, config->GetString(key));
      }
    if (!hooks_.raw_directory.empty() && config->HasKey("name") &&
        !TraceRawFiles::ValidName(config->GetString("name").ToString())) {
      reply(false, nullptr, "Invalid native raw trace name");
      return;
    }
    bool ok = false;
    if (action == "start") {
      TraceJournal::Options options;
      if (!Boolean(config, "screenshots", options.screenshots) ||
          !Boolean(config, "sources", options.sources)) {
        reply(false, nullptr, "Invalid native trace capture option");
        return;
      }
      if (config->HasKey("snapshots")) {
        if (config->GetType("snapshots") == VTYPE_BOOL)
          options.dom = config->GetBool("snapshots");
        else if (config->GetType("snapshots") == VTYPE_DICTIONARY) {
          auto snapshots = config->GetDictionary("snapshots");
          if (!Boolean(snapshots, "dom", options.dom) ||
              !Boolean(snapshots, "screen", options.action_png) ||
              !Boolean(snapshots, "aria", options.aria)) {
            reply(false, nullptr, "Invalid native trace snapshot option");
            return;
          }
        } else {
          reply(false, nullptr, "Invalid native trace snapshot option");
          return;
        }
      }
      if ((options.action_png && !hooks_.action_png) || (options.aria && !hooks_.aria)) {
        reply(false, nullptr,
              "Native trace action screenshot/accessibility capture is unavailable");
        return;
      }
      if (options.sources && !hooks_.source) {
        reply(false, nullptr, "Native trace source capture is unavailable");
        return;
      }
      if (config->HasKey("name")) {
        if (config->GetType("name") != VTYPE_STRING) {
          reply(false, nullptr, "Invalid native trace name");
          return;
        }
        options.name = config->GetString("name");
      }
      ok = journal_.Start(context, std::move(options), JSON(context_event), error);
      if (ok) errors_.erase(context);
    } else {
      EndGroups(context);
      ok = journal_.StartChunk(context, JSON(context_event), error);
    }
    if (ok && hooks_.begin_session &&
        !hooks_.begin_session(journal_.Current(context), action == "start", error)) {
      std::string rollback;
      if (action == "start")
        journal_.Stop(context, archive, false, rollback);
      else
        journal_.StopChunk(context, archive, false, rollback);
      reply(false, nullptr, error.empty() ? "Native trace capture session unavailable" : error);
      return;
    }
    if (ok) {
      const auto lease = journal_.Current(context);
      chunk_names_[context] =
          config->HasKey("name")
              ? config->GetString("name").ToString()
              : hooks_.raw_prefix + "-" + std::to_string(getpid()) + "-" + std::to_string(context) +
                    "-" + std::to_string(lease.session) + "-" + std::to_string(lease.chunk);
      for (auto it = calls_.begin(); it != calls_.end();)
        if (it->second.context == context)
          it = calls_.erase(it);
        else
          ++it;
      if (live_) live_->Open(lease, chunk_names_[context]);
      hooks_.request_capture(context);
    }
    reply(ok, ok ? Scope(journal_.Current(context)) : nullptr, error);
    return;
  }
  if (action == "discard" || action == "discardChunk") {
    const auto current =
        action == "discard" ? journal_.SessionLease(context) : journal_.Current(context);
    const auto session = config->GetType("session") == VTYPE_INT ? double(config->GetInt("session"))
                                                                 : config->GetDouble("session"),
               chunk = config->GetType("chunk") == VTYPE_INT ? double(config->GetInt("chunk"))
                                                             : config->GetDouble("chunk");
    if (!std::isfinite(session) || !std::isfinite(chunk) || session != double(current.session) ||
        (action == "discardChunk" && chunk != double(current.chunk))) {
      reply(true, nullptr, "");
      return;
    }
  }
  if (action != "stop" && action != "stopChunk" && action != "discard" &&
      action != "discardChunk") {
    reply(false, nullptr, "Unsupported native trace action");
    return;
  }
  std::string path;
  if (config->HasKey("path")) {
    if (config->GetType("path") != VTYPE_STRING || (path = config->GetString("path")).empty() ||
        path.find('\0') != std::string::npos) {
      reply(false, nullptr, "Invalid native trace artifact path");
      return;
    }
  }
  const bool capture_pending = journal_.Current(context).context &&
                               ((hooks_.pending_capture && hooks_.pending_capture(context)) ||
                                (live_ && live_->Busy(context)));
  if (capture_pending && (terminal_.contains(owner) || pending_.contains(owner))) {
    reply(false, nullptr, "Native trace stop is already pending for this owner");
    return;
  }
  // A destination that cannot take the file fails the stop while the trace
  // still exists, so the caller can stop again and keep it. A stop that waits
  // for capture checks when it resumes: a live writer may yet make the directory.
  if (!capture_pending && !path.empty() && action != "discard" && action != "discardChunk") {
    std::string resolved;
    if (!TraceArtifactPath(path, resolved, error)) {
      reply(false, nullptr, error);
      return;
    }
    if (pending_.contains(owner) || paths_.contains(resolved)) {
      reply(false, nullptr, "Native trace artifact writer identity collision or exhaustion");
      return;
    }
  }
  const auto ending = journal_.SessionLease(context);
  if (ending.context && hooks_.seal_session) hooks_.seal_session(ending);
  if (capture_pending) {
    terminal_.emplace(owner, Terminal{context, config->Copy(false), deadline, std::move(reply)});
    stopping_.insert(context);
    if (live_) live_->Pause(context);
    if (hooks_.wake) hooks_.wake();
    return;
  }
  EndGroups(context);
  const bool stop_session = action == "stop" || action == "discard";
  const bool discarded = action == "discard" || action == "discardChunk";
  const std::string raw_name =
      !discarded && !hooks_.raw_directory.empty() && journal_.Current(context).context
          ? chunk_names_[context]
          : "";
  const bool exported = !discarded && (!path.empty() || !raw_name.empty());
  const bool ok = stop_session ? journal_.Stop(context, archive, exported, error)
                               : journal_.StopChunk(context, archive, exported, error);
  if (ok && stop_session && ending.context && hooks_.end_session) hooks_.end_session(ending);
  for (auto it = calls_.begin(); it != calls_.end();)
    if (it->second.context == context)
      it = calls_.erase(it);
    else
      ++it;
  if (ok) {
    chunk_names_.erase(context);
  }
  if (!ok) {
    reply(false, nullptr, error);
    return;
  }
  if (const auto failed = errors_.find(context); failed != errors_.end()) {
    error = failed->second;
    errors_.erase(failed);
    if (live_) live_->Abort(context);
    reply(false, nullptr, error);
    return;
  }
  if (!exported) {
    if (live_) live_->Abort(context);
    reply(true, nullptr, "");
    return;
  }
  auto live_state = live_ ? live_->Take(context) : TraceLiveRaw::State{};
  Save(owner, context, deadline, std::move(archive), path, raw_name, std::move(reply),
       std::move(live_state));
}
void TraceControls::Save(int owner, int context, double deadline, TraceArchive archive,
                         const std::string& requested, const std::string& raw_name, Reply reply,
                         TraceLiveRaw::State live_state) {
  std::error_code code;
  std::string path, raw_directory;
  std::vector<std::string> paths;
  if (!requested.empty()) {
    std::string error;
    if (!TraceArtifactPath(requested, path, error)) {
      reply(false, nullptr, error);
      return;
    }
    paths.push_back(path);
  }
  if (!raw_name.empty()) {
    const auto raw = std::filesystem::weakly_canonical(
        std::filesystem::absolute(hooks_.raw_directory, code), code);
    if (code) {
      reply(false, nullptr,
            "Native raw trace directory resolution failed: " + TraceFileError(code));
      return;
    }
    raw_directory = raw.string();
    for (const char* extension : {".trace", ".network", ".stacks"})
      paths.push_back((raw / (raw_name + extension)).string());
  }
  const bool collision = std::any_of(paths.begin(), paths.end(), [this](const auto& candidate) {
    return paths_.contains(candidate);
  });
  if (pending_.contains(owner) || collision ||
      std::set<std::string>(paths.begin(), paths.end()).size() != paths.size() ||
      generation_ >= 9007199254740991ULL) {
    reply(false, nullptr, "Native trace artifact writer identity collision or exhaustion");
    return;
  }
  const auto pending = std::make_shared<Pending>();
  pending->bytes = archive.Bytes();
  pending->context = context;
  pending->generation = ++generation_;
  pending->deadline = deadline;
  pending->reply = std::move(reply);
  pending->path = path;
  pending->raw_directory = raw_directory;
  pending->raw_name = raw_name;
  pending->paths = paths;
  pending_[owner] = pending;
  for (const auto& key : paths) paths_[key] = owner;
  ++physical_;
  archive_bytes_ += pending->bytes;
  if (hooks_.wake) hooks_.wake();
  const auto weak = weak_from_this();
  const auto post = hooks_.post;
  const auto expires = deadline
                           ? std::chrono::steady_clock::now() +
                                 std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                     std::chrono::duration<double, std::milli>(
                                         std::max(0.0, deadline - hooks_.now())))
                           : std::chrono::steady_clock::time_point::max();
  try {
    pending->worker = std::thread([weak, pending, post, expires, live_state = std::move(live_state),
                                   archive = std::move(archive)]() mutable {
      std::vector<uint8_t> bytes;
      std::string error;
      bool ok = false;
      std::string temporary;
      int descriptor = -1;
      bool created = false;
      TraceRawFiles raw;
      try {
        ok = pending->path.empty() || archive.Encode(bytes, error);
        temporary = pending->path + ".suitecut-trace-XXXXXX";
        if (ok && !pending->canceled && !pending->path.empty()) {
          descriptor = mkstemp(temporary.data());
          created = descriptor >= 0;
          if (descriptor < 0) {
            ok = false;
            error = "Could not create native trace artifact: " +
                    TraceFileError(std::error_code(errno, std::generic_category()));
          }
        }
        for (size_t offset = 0; ok && !pending->canceled && offset < bytes.size();) {
          const auto count = write(descriptor, bytes.data() + offset,
                                   std::min(size_t(1048576), bytes.size() - offset));
          if (count < 0 && errno == EINTR) continue;
          if (count <= 0) {
            ok = false;
            error = "Could not write native trace artifact";
            break;
          }
          offset += size_t(count);
        }
        if (descriptor >= 0) {
          if (ok && !pending->canceled && fsync(descriptor) != 0) {
            ok = false;
            error = "Could not flush native trace artifact";
          }
          if (close(descriptor) != 0 && ok) {
            ok = false;
            error = "Could not close native trace artifact";
          }
          descriptor = -1;
        }
        if (pending->canceled) {
          ok = false;
          error = "Native trace artifact operation canceled";
        }
        if (ok && !pending->canceled && !pending->raw_name.empty())
          ok = live_state ? raw.PrepareLive(archive, pending->raw_directory, pending->raw_name,
                                            pending->canceled, live_state, error)
                          : raw.Prepare(archive, pending->raw_directory, pending->raw_name,
                                        pending->canceled, error);
        {
          if (pending->canceled) {
            ok = false;
            error = "Native trace artifact operation canceled";
          }
          if (ok && !pending->raw_name.empty())
            ok = raw.Commit(error, &pending->canceled,
                            [expires] { return std::chrono::steady_clock::now() < expires; });
          if (ok && (pending->canceled || std::chrono::steady_clock::now() >= expires)) {
            ok = false;
            error = "Native trace artifact original deadline expired or operation canceled";
          }
          if (ok && !pending->path.empty()) {
            std::error_code code;
            std::filesystem::rename(temporary, pending->path, code);
            if (code) {
              ok = false;
              error = "Could not commit native trace artifact: " + TraceFileError(code);
            }
          }
        }
      } catch (const std::exception& exception) {
        ok = false;
        error = "Native trace artifact writer failed: " + std::string(exception.what());
        if (descriptor >= 0) close(descriptor);
      }
      if (created) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
      }
      pending->ok = ok;
      pending->error = std::move(error);
      pending->completed.store(true, std::memory_order_release);
      auto complete = [weak, pending] {
        if (const auto self = weak.lock()) self->Tick(self->hooks_.now());
      };
      try {
        if (post)
          post(std::move(complete));
        else
          CefPostTask(TID_UI, new TraceTask(std::move(complete)));
      } catch (...) { /* Owner Tick drains completed physical work after a failed post. */
      }
    });
  } catch (const std::exception& exception) {
    --physical_;
    archive_bytes_ -= pending->bytes;
    for (const auto& key : pending->paths) paths_.erase(key);
    pending_.erase(owner);
    auto failed = std::exchange(pending->reply, nullptr);
    if (failed)
      failed(false, nullptr,
             "Could not start native trace artifact writer: " + std::string(exception.what()));
  }
}
void TraceControls::Finish(int owner, uint64_t generation, bool ok, const std::string& error,
                           Dict result) {
  const auto found = pending_.find(owner);
  if (found == pending_.end() || found->second->generation != generation) return;
  auto pending = found->second;
  if (pending->worker.joinable()) pending->worker.join();
  --physical_;
  archive_bytes_ -= pending->bytes;
  for (const auto& key : pending->paths) paths_.erase(key);
  auto reply = std::exchange(pending->reply, nullptr);
  pending_.erase(found);
  if (reply) reply(ok, result, error);
  if (hooks_.settled_context) hooks_.settled_context(pending->context);
  if (hooks_.wake) hooks_.wake();
}
void TraceControls::Cancel(int owner) {
  if (const auto terminal = terminal_.find(owner); terminal != terminal_.end()) {
    auto work = std::move(terminal->second);
    terminal_.erase(terminal);
    stopping_.erase(work.context);
    if (live_) live_->Abort(work.context);
    TraceArchive discarded;
    std::string error;
    EndGroups(work.context);
    if (work.config->GetString("action") == "stop" ||
        work.config->GetString("action") == "discard") {
      const auto ending = journal_.SessionLease(work.context);
      journal_.Stop(work.context, discarded, false, error);
      if (ending.context && hooks_.end_session) hooks_.end_session(ending);
    } else
      journal_.StopChunk(work.context, discarded, false, error);
    errors_.erase(work.context);
    chunk_names_.erase(work.context);
    if (work.reply) work.reply(false, nullptr, "Native trace capture stop canceled");
    return;
  }
  const auto found = pending_.find(owner);
  if (found == pending_.end()) return;
  found->second->canceled = true;
  auto reply = std::exchange(found->second->reply, nullptr);
  if (reply) reply(false, nullptr, "Native trace artifact operation canceled");
}
void TraceControls::Tick(double now) {
  if (live_) live_->Tick(now);
  std::vector<int> ready;
  for (const auto& [owner, work] : terminal_)
    if (work.deadline > 0 && now >= work.deadline)
      ready.push_back(owner);
    else if ((!hooks_.pending_capture || !hooks_.pending_capture(work.context)) &&
             (!live_ || !live_->Busy(work.context)))
      ready.push_back(owner);
  for (const auto owner : ready) {
    const auto found = terminal_.find(owner);
    if (found == terminal_.end()) continue;
    if (found->second.deadline > 0 && now >= found->second.deadline) {
      Cancel(owner);
      continue;
    }
    auto work = std::move(found->second);
    terminal_.erase(found);
    stopping_.erase(work.context);
    const NativeWorkOriginFrame handler_origin(work.origin.Origin());
    Handle(owner, work.context, std::move(work.config), work.deadline,
           std::exchange(work.reply, nullptr));
  }
  std::vector<int> expired;
  for (const auto& [owner, pending] : pending_)
    if (pending->reply && pending->deadline > 0 && now >= pending->deadline)
      expired.push_back(owner);
  for (int owner : expired) Cancel(owner);
  std::vector<int> completed;
  for (const auto& [owner, pending] : pending_)
    if (pending->completed.load(std::memory_order_acquire)) completed.push_back(owner);
  for (int owner : completed) {
    const auto pending = pending_.at(owner);
    auto result = CefDictionaryValue::Create();
    result->SetString("path", pending->path);
    Finish(owner, pending->generation, pending->ok, pending->error, result);
  }
}
void TraceControls::Closed(int context) {
  if (live_) live_->Abort(context);
  const auto ending = journal_.SessionLease(context);
  journal_.Closed(context);
  chunk_names_.erase(context);
  if (ending.context && hooks_.end_session) hooks_.end_session(ending);
  errors_.erase(context);
  for (auto it = calls_.begin(); it != calls_.end();)
    if (it->second.context == context)
      it = calls_.erase(it);
    else
      ++it;
  std::vector<int> owners;
  for (const auto& [owner, work] : terminal_)
    if (work.context == context) owners.push_back(owner);
  for (const auto& [owner, pending] : pending_)
    if (pending->context == context) owners.push_back(owner);
  for (int owner : owners) Cancel(owner);
}
void TraceControls::Clear() {
  if (live_) live_->Clear();
  if (hooks_.end_session)
    for (const auto& lease : journal_.Sessions()) hooks_.end_session(lease);
  journal_.Clear();
  std::vector<int> owners;
  for (const auto& [owner, work] : terminal_) owners.push_back(owner);
  for (const auto& [owner, pending] : pending_) owners.push_back(owner);
  for (int owner : owners) Cancel(owner);
  calls_.clear();
  errors_.clear();
  chunk_names_.clear();
}
bool TraceControls::ContextReady(int context) const {
  if (stopping_.contains(context) || (live_ && live_->Busy(context))) return false;
  for (const auto& [owner, pending] : pending_)
    if (pending->context == context) return false;
  return true;
}
void TraceControls::Diagnostics(Dict output) const {
  output->SetInt("nativeTraceContexts", int(journal_.Contexts()));
  output->SetDouble("nativeTraceBytes", double(journal_.Bytes()));
  output->SetInt("nativeTracePhysical", int(PhysicalCount()));
  output->SetDouble("nativeTraceLiveSnapshotBytes", live_ ? double(live_->Bytes()) : 0);
  output->SetInt("nativeTraceWaitingStop", int(terminal_.size()));
  output->SetInt("nativeTracePendingActions", int(calls_.size()));
}
}  // namespace suitecut
