// SPDX-License-Identifier: MIT
// What a person would lose if a page's renderer ended now, as far as the
// engine knows without asking the page: what was typed, whether the page has a
// camera or microphone, and what it is sending. A look at the page
// (page/sleep.cc) adds what only the page knows. Free of CEF, for its check.
#pragma once
#include <set>
#include <string>

namespace suitecut {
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
    sending_.clear();
  }
  void Written() { written_ = true; }
  void Captures(bool captures) { captures_ = captures; }
  void Looked(const State& state) { looked_ = state; }
  // A request the page began, by method; one that only reads is no loss.
  // A redirect can turn a request that writes into one that reads.
  void Began(const std::string& request, const std::string& method) {
    if (method == "GET" || method == "HEAD" || method == "OPTIONS")
      sending_.erase(request);
    else
      sending_.insert(request);
  }
  void Ended(const std::string& request) { sending_.erase(request); }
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
  bool Sending() const { return !sending_.empty(); }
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
  bool written_ = false, captures_ = false;
  State looked_, told_;
  std::set<std::string> sending_, traces_;
};
}  // namespace suitecut
