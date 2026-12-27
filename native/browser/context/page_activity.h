// SPDX-License-Identifier: MIT
// What a person would lose if a page's renderer ended now, as far as the
// engine knows without asking the page: what was typed, whether the page has a
// camera or microphone, what it is sending, and what it did while nobody saw
// it. A look at the page (page/sleep.cc) adds what only the page knows. Free of
// CEF, for its check. Times are milliseconds on any one clock.
#pragma once
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace suitecut {
// What a host may choose for one sleep; what it leaves out is as in Chrome,
// where Chrome has such a rule. What a person typed, sends, plays or has a
// camera or call open for is not a choice.
struct SleepRules {
  // How long after a sound a page may be between two.
  double sound_ms = 60'000;
  // How long a page may wait for more of an answer to what it sent. One that
  // ignores the answer is never seen to finish.
  double answer_ms = 60'000;
  // How long after its load a page may still be setting its title and icon.
  double settle_ms = 5'000;
  // How long a page may take over its pagehide handlers; 0 does not run them.
  double leave_ms = 1'000;
  // Whether these keep a page awake: a title or icon that changed unseen,
  // notifications it may show, a PDF, a sound or video paused part way.
  bool changes = true, notifications = true, pdf = true, paused = true;
};

class PageActivity {
 public:
  struct State {
    bool audible = false, capturing = false, edited = false;
    bool operator==(const State&) const = default;
  };

  // The main frame has a new document: nothing was done in it yet. Whether
  // the page captures is CEF's to say, and it does when that ends.
  void Document() {
    written_ = false;
    looked_ = {};
    sounding_ = false;
    sounded_ = searched_ = rested_ = changed_ = 0;
  }
  // The page's renderer is gone, and what it was sending with it.
  void RendererGone() {
    Document();
    captures_ = false;
    sending_.clear();
  }
  void Written() { written_ = true; }
  void Captures(bool captures) { captures_ = captures; }
  void Looked(const State& state, double now) {
    looked_ = state;
    // Nothing tells when a sound ends: it counts to the first look without it.
    if (state.audible || sounding_) sounded_ = now;
    sounding_ = state.audible;
  }
  // The page starts to make a sound, whatever makes it.
  void Sounded(double now) {
    looked_.audible = true;
    sounding_ = true;
    sounded_ = now;
    searched_ = 0;
  }
  // A listing that sees nothing play in the documents of a page that sounded
  // has more to look at: a player that only a script holds, as a music site's.
  // Finding those costs the page a garbage collection, so it is done once for
  // a sound that starts and then every |kSearchMs|; in between the last search
  // stands.
  static constexpr double kSearchMs = 15'000;
  bool Sounding() const { return sounding_; }
  bool SearchDue(double now) const {
    return sounding_ && (!searched_ || now - searched_ >= kSearchMs);
  }
  void Searched(double now) { searched_ = now; }
  bool SoundedWithin(double ms, double now) const { return sounded_ && now - sounded_ < ms; }

  void Loading(bool loading, double now) { rested_ = loading ? 0 : now; }
  // The page's title or icon is |value| now. One that changes them after its
  // load while nobody sees it tells a person something: a message came.
  void Shows(const std::string& what, const std::string& value, bool hidden, double now) {
    auto& shown = shows_[what];
    if (shown == value) return;
    shown = value;
    if (hidden && rested_) changed_ = now - rested_;
  }
  void Seen() { changed_ = 0; }
  bool ChangedUnseen(double settle_ms) const { return changed_ > 0 && changed_ >= settle_ms; }

  // A request the page began, by method; one that only reads is no loss.
  // A redirect can turn a request that writes into one that reads. |session|
  // and |id| name it, |frame| and |loader| the document that sent it.
  void Began(const std::string& session, const std::string& id, const std::string& method,
             const std::string& frame, const std::string& loader) {
    if (method == "GET" || method == "HEAD" || method == "OPTIONS")
      sending_.erase({session, id});
    else
      sending_[{session, id}] = {frame, loader, 0};
  }
  // The server began to answer it, or sent more of the answer.
  void Answered(const std::string& session, const std::string& id, double now) {
    if (sending_.empty()) return;
    if (const auto sent = sending_.find({session, id}); sent != sending_.end())
      sent->second.answered = now;
  }
  void Ended(const std::string& session, const std::string& id) { sending_.erase({session, id}); }
  // A frame's document that comes from another process is told of in that one's session.
  void Moved(const std::string& previous, const std::string& session, const std::string& id) {
    if (auto request = sending_.extract({previous, id}); !request.empty()) {
      request.key().first = session;
      sending_.insert(std::move(request));
    }
  }
  // Chromium reports no end for what a document left unanswered. A frame that
  // shows another one, or is gone (|loader| is ""), sends nothing from the old;
  // the main frame takes every other frame and worker with it.
  void FrameShows(const std::string& frame, const std::string& loader, bool main) {
    std::erase_if(sending_, [&](const auto& request) {
      return (main || request.second.frame == frame) &&
             (loader.empty() || request.second.loader != loader);
    });
  }
  // A worker or another process's frame ended, by its DevTools session.
  void SessionEnded(const std::string& session) {
    std::erase_if(sending_, [&](const auto& request) { return request.first.first == session; });
  }
  // A DevTools method that starts or ends a capture of the renderer.
  void Traced(const std::string& method) {
    if (method == "Tracing.start" || method == "Profiler.start") traces_.insert(method);
    if (method == "Tracing.end") traces_.erase("Tracing.start");
    if (method == "Profiler.stop") traces_.erase("Profiler.start");
  }

  // What needs no look at the page, which may have changed since the last.
  State Known() const { return {false, captures_, written_}; }
  State Now() const {
    return {looked_.audible, captures_ || looked_.capturing, written_ || looked_.edited};
  }
  // Whether something waits for an answer, or got a part of one within |answer_ms|.
  bool Sending(double answer_ms, double now) const {
    return std::any_of(sending_.begin(), sending_.end(), [&](const auto& request) {
      return !request.second.answered || now - request.second.answered < answer_ms;
    });
  }
  bool Tracing() const { return !traces_.empty(); }
  // Whether Now() differs from what the last call that said so saw.
  bool Changed() {
    const auto now = Now();
    if (now == told_) return false;
    told_ = now;
    return true;
  }

  // Whether a key press may write in the page. |modifiers| are DevTools' (1
  // Alt, 2 Control, 4 Meta, 8 Shift). A key the page only scrolls or moves by
  // counts too when it has text (a space): nothing here says what had focus.
  static bool KeyWrites(const std::string& type, const std::string& key, const std::string& text,
                        int modifiers) {
    if (type != "keyDown" && type != "rawKeyDown" && type != "char") return false;
    if (key == "Backspace" || key == "Delete" || (key == "Insert" && (modifiers & 8))) return true;
    if (key == "Tab" || key == "Escape") return false;
    if (modifiers & (2 | 4)) {
      // Shortcuts that edit nothing: select all, copy, find, reload, zoom.
      static const std::set<std::string> reads{"a", "c", "f", "g", "r", "l", "+", "-", "=", "0"};
      if (key.size() != 1) return key == "Enter";
      const char lower = key[0] >= 'A' && key[0] <= 'Z' ? static_cast<char>(key[0] + 32) : key[0];
      return !reads.contains(std::string(1, lower));
    }
    return !text.empty();
  }

 private:
  struct Sender {
    std::string frame, loader;
    double answered = 0;  // 0: not yet
  };
  bool written_ = false, captures_ = false, sounding_ = false;
  double sounded_ = 0, searched_ = 0, rested_ = 0;  // 0: never, or loading
  double changed_ = 0;  // how long after the load it last changed unseen
  State looked_, told_;
  std::map<std::string, std::string> shows_;
  std::map<std::pair<std::string, std::string>, Sender> sending_;
  std::set<std::string> traces_;
};
}  // namespace suitecut
