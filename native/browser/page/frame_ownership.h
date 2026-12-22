// SPDX-License-Identifier: MIT
#pragma once
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Which DevTools session speaks for each frame, and which script contexts the frame has there.
//
// A frame that moves to a process of its own gets a child session. The browser process reports
// that session's opening and closing itself; everything else comes from the process a session
// belongs to, in order, but possibly long after the frame has moved on. So:
//
//   - While a frame's child session is open, that session alone speaks for the frame. When it
//     closes, the frame is again its opener's.
//   - What a session says of a frame's contexts is kept for that session. A frame that started
//     to move and did not still has the contexts it had.
//   - A frame belongs to the document it is in, and goes when that document's session says the
//     document is replaced, swapped out or closed. No session brings its own frame into being:
//     once the frame is removed, what its session still reports is about nothing.
//   - When a session's process dies its contexts and the frames inside its document go. The
//     session stays open: it still speaks for the frame, which has no document until the next.
//
// tests/frame_ownership_test.cc tries this against every order Chromium's reports can come in,
// and writes docs/internals/native-frame-ownership.md.
namespace suitecut {
struct FrameContexts {
  int context = 0, utility_context = 0;
  std::string context_identity, utility_identity, origin;
};
struct FrameOwner : FrameContexts {
  std::string id, parent;
  std::string session;   // Speaks for the frame.
  std::string holder;    // Speaks for the document the frame is in.
  bool crashed = false;  // Its process died, and it has had no document since.
};
struct FrameContext {
  std::string frame;
  bool main = false;  // The page's own world; otherwise the engine's DOM world.
  int id = 0;
  std::string identity, origin;
};

// Frame is FrameOwner or derives from it. Sessions are DevTools session ids; the page's is "".
template <class Frame>
class FrameOwnership {
 public:
  // Tree is an entry of a Page.getFrameTree reply. Restored is a document that comes back from
  // the back/forward cache with its contexts.
  enum class Report { Tree, Attached, Navigated, Restored };

  std::map<std::string, Frame>& frames() { return frames_; }
  const std::map<std::string, Frame>& frames() const { return frames_; }
  // The open child sessions and the frame each was opened for.
  const std::map<std::string, std::string>& sessions() const { return sessions_; }
  // The number of frames with contexts kept for a session that does not speak for them.
  size_t aside() const { return aside_.size(); }

  // A child session opened for a frame of the opener's. Returns the frame, now the child's.
  Frame* SessionOpened(const std::string& child, const std::string& id, const std::string& opener) {
    sessions_[child] = id;
    openers_[child] = opener;
    auto* frame = Find(id);
    if (frame) Give(*frame, child);
    return frame;
  }

  // Returns the session's frame, which is its opener's again. It has contexts if it never left
  // the opener's process, or is back there already.
  Frame* SessionClosed(const std::string& child) {
    const auto opened = sessions_.find(child);
    if (opened == sessions_.end()) return nullptr;
    const auto id = opened->second, opener = openers_.at(child);
    sessions_.erase(opened);
    openers_.erase(child);
    for (auto& [name, frame] : frames_)
      if (frame.session == child) EndContexts(frame);
    Forget(child);
    auto* frame = Find(id);
    if (!frame || frame->session != child) return nullptr;
    Give(*frame, opener);
    return frame;
  }

  // Returns the frame if the report is to be believed, null if it is out of date.
  Frame* Reported(Report report, const std::string& id, const std::string& parent,
                  const std::string& session) {
    auto* frame = Find(id);
    if (!frame) {
      if (!MayCreate(id, session)) return nullptr;
      frame = &frames_[id];
      frame->id = id;
      frame->session = frame->holder = session;
      Take(*frame);
    } else if (frame->session != session) {
      // The contexts kept for the session are those of the document it replaces.
      if (report == Report::Navigated) Drop(id, session);
      return nullptr;
    }
    // A child session does not know its own frame's parent.
    if (session.empty() || !parent.empty()) frame->parent = parent;
    if (report == Report::Navigated) {
      EndContexts(*frame);
      frame->crashed = false;
    }
    return frame;
  }

  // Returns the frame if the context is one to use now.
  Frame* ContextCreated(const FrameContext& context, const std::string& session) {
    auto* frame = Find(context.frame);
    // The page's contexts are reported before its frame tree is. A child session's context for
    // an unknown frame is kept until the frame is reported.
    if (!frame && session.empty()) {
      frame = &frames_[context.frame];
      frame->id = context.frame;
    }
    if (!Open(session)) return nullptr;
    const bool owner = frame && frame->session == session;
    auto& contexts = owner ? Contexts(*frame) : aside_[context.frame][session];
    (context.main ? contexts.context : contexts.utility_context) = context.id;
    (context.main ? contexts.context_identity : contexts.utility_identity) = context.identity;
    if (context.main) contexts.origin = context.origin;
    return owner ? frame : nullptr;
  }

  // The session's process has let go of the frame, which lives on elsewhere. Returns the frame
  // if it was still the session's.
  Frame* Swapped(const std::string& id, const std::string& session) {
    Drop(id, session);
    auto* frame = Find(id);
    if (!frame || frame->session != session) return nullptr;
    EndContexts(*frame);
    return frame;
  }

  // ended(frame, main) is called for each context in use, before it goes. An empty identity
  // matches any context with the id.
  template <class Ended>
  void ContextDestroyed(const std::string& session, int id, const std::string& identity,
                        Ended&& ended) {
    const auto matches = [&](int context, const std::string& known) {
      return context && context == id && (identity.empty() || known == identity);
    };
    for (auto& [name, frame] : frames_) {
      if (frame.session != session) continue;
      if (matches(frame.context, frame.context_identity)) {
        ended(frame, true);
        frame.context = 0;
        frame.context_identity.clear();
      }
      if (matches(frame.utility_context, frame.utility_identity)) {
        ended(frame, false);
        frame.utility_context = 0;
        frame.utility_identity.clear();
      }
    }
    std::erase_if(aside_, [&](auto& row) {
      const auto found = row.second.find(session);
      if (found == row.second.end()) return false;
      auto& contexts = found->second;
      if (matches(contexts.context, contexts.context_identity)) {
        contexts.context = 0;
        contexts.context_identity.clear();
      }
      if (matches(contexts.utility_context, contexts.utility_identity)) {
        contexts.utility_context = 0;
        contexts.utility_identity.clear();
      }
      if (!contexts.context && !contexts.utility_context) row.second.erase(found);
      return row.second.empty();
    });
  }

  // cleared(frame) is called for each of the session's frames, before its contexts go.
  template <class Cleared>
  void ContextsCleared(const std::string& session, Cleared&& cleared) {
    Forget(session);
    for (auto& [name, frame] : frames_) {
      if (frame.session != session) continue;
      cleared(frame);
      EndContexts(frame);
    }
  }

  // The child session's process died. Call after ContextsCleared.
  void Crashed(const std::string& session) {
    const auto opened = sessions_.find(session);
    auto* frame = opened == sessions_.end() ? nullptr : Find(opened->second);
    if (frame && frame->session == session) frame->crashed = true;
  }

  std::set<std::string> Subtree(const std::string& root) const {
    std::set<std::string> found{root};
    for (size_t before = 0; before != found.size();) {
      before = found.size();
      for (const auto& [id, frame] : frames_)
        if (found.contains(frame.parent)) found.insert(id);
    }
    return found;
  }
  // The frames in the document that a session has in a frame.
  std::vector<std::string> Children(const std::string& parent, const std::string& holder) const {
    std::vector<std::string> found;
    for (const auto& [id, frame] : frames_)
      if (frame.parent == parent && frame.holder == holder) found.push_back(id);
    return found;
  }
  // The frames inside the documents of a session. They end when it closes.
  std::vector<std::string> Held(const std::string& holder) const {
    std::vector<std::string> found;
    for (const auto& [id, frame] : frames_)
      if (frame.holder == holder) found.push_back(id);
    return found;
  }
  void Removed(const std::string& id) {
    aside_.erase(id);
    frames_.erase(id);
  }
  // All that decides what happens next, for comparing two histories.
  std::string Describe() const {
    std::string text;
    const auto put = [&](const std::string& value) { text += value + '\n'; };
    const auto contexts = [&](const FrameContexts& c) {
      put(std::to_string(c.context) + ' ' + c.context_identity + ' ' +
          std::to_string(c.utility_context) + ' ' + c.utility_identity + ' ' + c.origin);
    };
    for (const auto& [id, frame] : frames_) {
      put(id + ' ' + frame.parent + ' ' + frame.session + ' ' + frame.holder +
          (frame.crashed ? " crashed" : ""));
      contexts(frame);
    }
    for (const auto& [child, id] : sessions_) put(child + " for " + id);
    for (const auto& [id, kept] : aside_)
      for (const auto& [session, c] : kept) {
        put(id + " in " + session);
        contexts(c);
      }
    return text;
  }
  void Clear() {
    frames_.clear();
    sessions_.clear();
    openers_.clear();
    aside_.clear();
  }

 private:
  static FrameContexts& Contexts(FrameOwner& frame) { return frame; }
  // The origin stays the last one known until there is another.
  static void EndContexts(FrameOwner& frame) {
    Contexts(frame) = {0, 0, {}, {}, std::move(frame.origin)};
  }
  Frame* Find(const std::string& id) {
    const auto found = frames_.find(id);
    return found == frames_.end() ? nullptr : &found->second;
  }
  bool Open(const std::string& session) const {
    return session.empty() || sessions_.contains(session);
  }
  // A child session can add frames inside its own frame, while that exists.
  bool MayCreate(const std::string& id, const std::string& session) const {
    if (session.empty()) return true;
    const auto opened = sessions_.find(session);
    return opened != sessions_.end() && opened->second != id && frames_.contains(opened->second);
  }
  // Hands the frame to a session, with the contexts that session has reported for it.
  void Give(Frame& frame, const std::string& session) {
    if (frame.context || frame.utility_context) aside_[frame.id][frame.session] = Contexts(frame);
    frame.session = session;
    frame.crashed = false;
    EndContexts(frame);
    Take(frame);
  }
  // Puts the contexts kept for the frame's session to use.
  void Take(Frame& frame) {
    const auto kept = aside_.find(frame.id);
    if (kept == aside_.end()) return;
    const auto own = kept->second.find(frame.session);
    if (own == kept->second.end()) return;
    Contexts(frame) = own->second;
    Drop(frame.id, frame.session);
  }
  void Drop(const std::string& id, const std::string& session) {
    const auto kept = aside_.find(id);
    if (kept == aside_.end()) return;
    kept->second.erase(session);
    if (kept->second.empty()) aside_.erase(kept);
  }
  void Forget(const std::string& session) {
    std::erase_if(aside_, [&](auto& row) {
      row.second.erase(session);
      return row.second.empty();
    });
  }

  std::map<std::string, Frame> frames_;
  std::map<std::string, std::string> sessions_;
  // The session that each child session was opened from.
  std::map<std::string, std::string> openers_;
  // Contexts that sessions other than a frame's own reported for it: frame, session.
  std::map<std::string, std::map<std::string, FrameContexts>> aside_;
};
}  // namespace suitecut
