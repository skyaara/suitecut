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
//   - A new document does not end a context. The first one of a frame can take over the window
//     of the empty document before it, with its contexts, and Chromium says nothing of them.
//     Those that do end are reported.
//   - A frame belongs to the document it is in, and goes when that document's session says the
//     document is replaced, swapped out or closed. Once it is removed, what its session still
//     reports is about nothing.
//   - The frames of a page that comes back from the back/forward cache are not reported again.
//     Every session there is asked for its frame tree, and only there can a session bring its own
//     frame into being.
//   - When a session's process dies its contexts and the frames inside its document go. The
//     session stays open: it still speaks for the frame, which has no document until the next.
//
// model-checking/frames/frame_ownership_test.cc tries this against every order Chromium's reports
// can come in, and writes model-checking/frames/SPEC.md.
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
  bool placed = false;   // The holder has reported the frame, not only its own session.
  // It has a document that came back from the back/forward cache. The frames in it are not
  // reported again: their sessions open, and all have to be asked for their frame trees.
  bool restored = false;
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

  // A child session opened for a frame of the opener's. Returns the frame, now the child's. The
  // frames of a page that is being restored are not known yet: they are reported by their own
  // sessions, which do not know where they are, so parent is what the browser process says.
  Frame* SessionOpened(const std::string& child, const std::string& id, const std::string& opener,
                       const std::string& parent) {
    sessions_[child] = id;
    openings_[child] = {opener, parent};
    auto* frame = Find(id);
    if (frame) Give(*frame, child);
    return frame;
  }

  // Returns the session's frame, which is its opener's again. It has contexts if it never left
  // the opener's process, or is back there already.
  Frame* SessionClosed(const std::string& child) {
    const auto opened = sessions_.find(child);
    if (opened == sessions_.end()) return nullptr;
    const auto id = opened->second, opener = openings_.at(child).opener;
    sessions_.erase(opened);
    openings_.erase(child);
    for (auto& [name, frame] : frames_)
      if (frame.session == child) EndContexts(frame);
    Forget(child);
    auto* frame = Find(id);
    if (!frame || frame->session != child) return nullptr;
    if (!frame->placed) {
      // Known from this session alone, as part of a restored page. It ends with it: see Held.
      frame->holder = child;
      return nullptr;
    }
    Give(*frame, opener);
    return frame;
  }

  // Returns the frame if the report is to be believed, null if it is out of date.
  Frame* Reported(Report report, const std::string& id, const std::string& parent,
                  const std::string& session) {
    const auto opened = sessions_.find(session);
    auto* own =
        opened != sessions_.end() && opened->second == id ? &openings_.at(session) : nullptr;
    if (report == Report::Navigated && own) own->crashed = false;
    auto* frame = Find(id);
    if (!frame) {
      if (!MayCreate(id, parent, session)) {
        if (own) own->asked = false;
        return nullptr;
      }
      frame = &frames_[id];
      frame->id = id;
      frame->session = session;
      frame->holder = own ? own->opener : session;
      frame->placed = !own;
      frame->parent = own ? own->parent : parent;
      const auto* in = Find(frame->parent);
      frame->restored = in && in->restored;
      // Its session can have opened before it was reported.
      for (const auto& [child, of] : sessions_)
        if (of == id) frame->session = child;
      const auto speaks = openings_.find(frame->session);
      frame->crashed = speaks != openings_.end() && speaks->second.crashed;
      Take(*frame);
      // What the page says of a frame that is leaving is the latest there is until its session
      // speaks.
      if (frame->session != session) return report == Report::Tree ? frame : nullptr;
    } else if (frame->session != session) {
      if (frame->holder == session) frame->placed = true;
      return nullptr;
    }
    // A child session does not know its own frame's parent.
    if (session.empty() || !parent.empty()) frame->parent = parent;
    if (report == Report::Navigated) frame->crashed = frame->restored = false;
    if (report == Report::Restored) frame->restored = true;
    return frame;
  }

  // Returns the frame if the context is one to use now.
  Frame* ContextCreated(const FrameContext& context, const std::string& session) {
    auto* frame = Find(context.frame);
    // The page's first contexts are reported before its frame tree is. Any other context of an
    // unknown frame is kept until the frame is reported.
    if (!frame && session.empty() && frames_.empty()) {
      frame = &frames_[context.frame];
      frame->id = context.frame;
      frame->placed = true;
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
    frame->restored = false;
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
    if (opened == sessions_.end()) return;
    openings_.at(session).crashed = true;
    auto* frame = Find(opened->second);
    if (!frame || frame->session != session) return;
    frame->crashed = true;
    frame->restored = false;
  }

  // The open sessions of a restored page whose frames are not known yet, each once. They can have
  // answered before the page was reported restored: ask them for their frame trees.
  std::vector<std::string> Unreported() {
    std::vector<std::string> found;
    for (auto& [child, opening] : openings_) {
      const auto& id = sessions_.at(child);
      if (opening.asked || Find(id) || !MayCreate(id, "", child)) continue;
      opening.asked = true;
      found.push_back(child);
    }
    return found;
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
  // for_good: the frame was taken out of its page. Otherwise its page is gone, which can come back
  // with it.
  void Removed(const std::string& id, bool for_good) {
    for (const auto& [child, of] : sessions_)
      if (of == id) {
        // What the frame's own session still reports is about nothing.
        if (for_good) openings_.at(child).over = true;
        openings_.at(child).asked = false;
      }
    // Contexts are for the sessions that reported them to end, while the frame can come back.
    if (for_good)
      aside_.erase(id);
    else if (auto* frame = Find(id); frame && !frame->session.empty())
      Keep(*frame);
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
          (frame.crashed ? " crashed" : "") + (frame.placed ? "" : " unplaced") +
          (frame.restored ? " restored" : ""));
      contexts(frame);
    }
    for (const auto& [child, id] : sessions_) {
      const auto& opening = openings_.at(child);
      put(child + " for " + id + " from " + opening.opener + " in " + opening.parent +
          (opening.over ? " over" : "") + (opening.asked ? " asked" : "") +
          (opening.crashed ? " crashed" : ""));
    }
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
    openings_.clear();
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
  struct Opened {
    std::string opener, parent;
    bool over = false;     // The frame it was opened for is gone.
    bool asked = false;    // Unreported has returned it.
    bool crashed = false;  // Its process died, and it has reported no document since.
  };
  // A frame comes into being in one that is known. If that is not known yet, its page is being
  // restored, and the frame tree that the session was asked for has both. A child session brings
  // its own frame into being only in a restored page.
  bool MayCreate(const std::string& id, const std::string& parent,
                 const std::string& session) const {
    if (session.empty()) return parent.empty() || frames_.contains(parent);
    const auto opened = sessions_.find(session);
    if (opened == sessions_.end()) return false;
    if (opened->second != id) return frames_.contains(opened->second) && frames_.contains(parent);
    const auto& opening = openings_.at(session);
    const auto in = frames_.find(opening.parent);
    return !opening.over && in != frames_.end() && in->second.restored;
  }
  // Hands the frame to a session, with the contexts that session has reported for it.
  void Give(Frame& frame, const std::string& session) {
    Keep(frame);
    frame.session = session;
    frame.crashed = false;
    EndContexts(frame);
    Take(frame);
  }
  void Keep(FrameOwner& frame) {
    if (frame.context || frame.utility_context) aside_[frame.id][frame.session] = Contexts(frame);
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
  // What each child session was opened from.
  std::map<std::string, Opened> openings_;
  // Contexts that sessions other than a frame's own reported for it: frame, session.
  std::map<std::string, std::map<std::string, FrameContexts>> aside_;
};
}  // namespace suitecut
