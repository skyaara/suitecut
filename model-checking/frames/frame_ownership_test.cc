// SPDX-License-Identifier: MIT
#include "page/frame_ownership.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <fstream>
#include <future>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Tries every order in which Chromium can report iframes moving between sessions, against the
// class the engine decides with (page/frame_ownership.h).
namespace {
using suitecut::FrameContext;
enum class Kind {
  Attached,
  Detached,
  FrameAttached,
  Tree,
  Navigated,
  Swap,
  Remove,
  Context,
  Destroyed,
  Cleared,
  Crashed
};
struct Event {
  Kind kind;
  std::string session;  // Who reports it.
  std::string frame, parent, child;
  bool main = false;
  int context = 0;
  std::string identity;
  int serial = 0, needs = 0;  // needs: the event that reaches the engine before this one.
  int move = 0;               // The move it is a report of; 0 if the engine asked for it.
  bool restored = false;      // A page that comes back from the back/forward cache.
  int document = 0;           // For Tree: the serial of the commit it is an answer after.
  std::string Text() const {
    const auto who = session.empty() ? std::string("page") : session;
    switch (kind) {
      case Kind::Attached:
        return "browser: " + child + " attached for " + frame;
      case Kind::Detached:
        return "browser: " + child + " detached";
      case Kind::FrameAttached:
        return who + ": frameAttached " + frame;
      case Kind::Tree:
        return who + ": frame tree lists " + frame;
      case Kind::Navigated:
        return who + ": frameNavigated " + frame + (restored ? " (restored)" : "");
      case Kind::Swap:
        return who + ": frameDetached(swap) " + frame;
      case Kind::Remove:
        return who + ": frameDetached(remove) " + frame;
      case Kind::Context:
        return who + ": " + (main ? "main" : "DOM") + " context " + identity + " for " + frame;
      case Kind::Destroyed:
        return who + ": context destroyed " + identity;
      case Kind::Cleared:
        return who + ": contexts cleared";
      case Kind::Crashed:
        return who + ": process crashed";
    }
    return "";
  }
};
using Ownership = suitecut::FrameOwnership<suitecut::FrameOwner>;
using Report = Ownership::Report;

// What the engine has been told: the commit it last believed of each frame, the frames that were
// removed, the child sessions that are open, and each context, with the frame and session it is
// of. A context leaves that list when its session reports it gone, or closes, or loses the frame.
// A navigation does not say that: the frame can keep its window.
struct Told {
  struct Of {
    std::string frame, session;
    bool main = false;
  };
  std::map<std::string, int> documents;
  std::set<std::string> removed;
  // The frames that were in a document that is gone, unless the page was restored since.
  std::set<std::string> away;
  std::map<std::string, std::string> open;
  std::map<std::string, Of> contexts;
  void End(const std::string& frame, const std::string& session) {
    std::erase_if(contexts, [&](const auto& row) {
      return row.second.frame == frame && row.second.session == session;
    });
  }
  void EndAll(const std::string& session) {
    std::erase_if(contexts, [&](const auto& row) { return row.second.session == session; });
  }
};

// What the engine does with one event, as page/events.cc and page/frames.cc do it.
void Deliver(Ownership& engine, Told& told, const std::map<std::string, std::string>& parents,
             const Event& event) {
  const auto remove = [&](const std::string& root, bool for_good = false) {
    for (const auto& id : engine.Subtree(root)) engine.Removed(id, for_good);
  };
  // The document that this ends, if its session speaks for the frame, had these frames.
  const auto* own =
      engine.sessions().contains(event.session) ? &engine.sessions().at(event.session) : nullptr;
  const auto ends = event.kind == Kind::Crashed && own ? *own : event.frame;
  if (event.kind == Kind::Navigated || event.kind == Kind::Swap || event.kind == Kind::Crashed)
    if (const auto f = engine.frames().find(ends);
        f != engine.frames().end() && f->second.session == event.session)
      for (const auto& [id, inside] : engine.frames())
        if (inside.parent == ends && inside.holder == event.session)
          for (const auto& each : engine.Subtree(id)) told.away.insert(each);
  if (event.restored) told.away.clear();
  switch (event.kind) {
    case Kind::Attached:
      told.open[event.child] = event.frame;
      engine.SessionOpened(event.child, event.frame, event.session, event.parent);
      break;
    case Kind::Detached: {
      // Closing a session closes those opened under it.
      std::vector<std::string> closing{event.child};
      for (size_t i = 0; i < closing.size(); ++i)
        for (const auto& [child, parent] : parents)
          if (parent == closing[i] && engine.sessions().contains(child)) closing.push_back(child);
      for (auto it = closing.rbegin(); it != closing.rend(); ++it) {
        told.open.erase(*it);
        told.EndAll(*it);
        engine.SessionClosed(*it);
        for (const auto& held : engine.Held(*it)) remove(held);
      }
      break;
    }
    case Kind::FrameAttached:
      engine.Reported(Report::Attached, event.frame, event.parent, event.session);
      break;
    case Kind::Tree:
      if (engine.Reported(Report::Tree, event.frame, event.parent, event.session))
        told.documents[event.frame] = event.document;
      break;
    case Kind::Navigated:
      // The document that is gone takes its frames with it.
      if (engine.Reported(event.restored ? Report::Restored : Report::Navigated, event.frame,
                          event.parent, event.session))
        told.documents[event.frame] = event.serial;
      for (const auto& child : engine.Children(event.frame, event.session)) remove(child);
      break;
    case Kind::Swap:
      engine.Swapped(event.frame, event.session);
      told.End(event.frame, event.session);
      for (const auto& child : engine.Children(event.frame, event.session)) remove(child);
      break;
    case Kind::Remove:
      told.removed.insert(event.frame);
      remove(event.frame, true);
      break;
    case Kind::Context:
      engine.ContextCreated({event.frame, event.main, event.context, event.identity, ""},
                            event.session);
      std::erase_if(told.contexts, [&](const auto& row) {
        return row.second.frame == event.frame && row.second.session == event.session &&
               row.second.main == event.main;
      });
      told.contexts[event.identity] = {event.frame, event.session, event.main};
      break;
    case Kind::Destroyed:
      told.contexts.erase(event.identity);
      engine.ContextDestroyed(event.session, event.context, event.identity, [](auto&, bool) {});
      break;
    case Kind::Crashed:
      told.EndAll(event.session);
      engine.ContextsCleared(event.session, [](auto&) {});
      engine.Crashed(event.session);
      for (const auto& held : engine.Held(event.session)) remove(held);
      break;
    case Kind::Cleared:
      engine.ContextsCleared(event.session, [](auto&) {});
      told.EndAll(event.session);
      break;
  }
}

// The browser: which process each frame is in, and what is on its way to the engine.
struct World {
  struct Frame {
    std::string id, parent;
    bool alive = false, crashed = false, gone = false;
    bool empty = false;  // It has the empty document it was made with: nothing was committed.
    std::string host;
    std::string main, dom;
    int main_id = 0, dom_id = 0, committed = 0;  // committed: serial of its last commit's report.
    int document = 0;                            // Serial of the report of the document it has.
    int inserted = 0;                            // Serial of the report that the frame exists.
    int closed = 0;    // Serial of the report that the session of a move called off closed.
    int replaced = 0;  // How many frames were in this place before.
  };
  Ownership engine;
  Told told;
  std::vector<Frame> frames;
  std::map<std::string, std::string> parents;          // Every child session and its parent.
  std::deque<Event> browser;                           // Reports of the browser process.
  std::map<std::string, std::deque<Event>> renderers;  // Reports of each session's process.
  std::set<std::string> live{""};                      // Sessions the engine has not seen close.
  std::map<std::string, int> next_context;
  std::vector<Frame> kept;      // The page in the back/forward cache, if there is one.
  std::set<std::string> asked;  // Sessions the engine waits for the frame tree of.
  int next_session = 1, serial = 0, actions = 0;
  // An engine with the bug that lost iframes before 0.1.2.
  bool loses_iframes = false;
  bool keeps = true;   // Pages can be kept in the back/forward cache.
  bool strict = true;  // Only the orders seen from Chromium; otherwise all its channels allow.

  Frame& At(const std::string& id) {
    return *std::find_if(frames.begin(), frames.end(), [&](const auto& f) { return f.id == id; });
  }
  Event& Say(std::deque<Event>& to, Event event) {
    event.serial = ++serial;
    event.move = actions;
    to.push_back(std::move(event));
    return to.back();
  }
  Event& Say(const std::string& session, Kind kind, const Frame& frame) {
    return Say(renderers[session], {kind, session, frame.id, frame.parent, "", false, 0, "", 0, 0});
  }
  std::string NewSession() {
    const auto n = std::to_string(next_session++);
    return (n.size() < 2 ? "S0" : "S") + n;
  }
  // How many moves the engine has not heard all of.
  size_t Behind() const {
    std::set<int> moves;
    for (const auto& e : browser) moves.insert(e.move);
    for (const auto& [session, queue] : renderers)
      for (const auto& e : queue) moves.insert(e.move);
    moves.erase(0);
    return moves.size();
  }
  void NewContext(Frame& frame, bool main) {
    const int id = ++next_context[frame.host];
    const auto identity = (frame.host.empty() ? "page" : frame.host) + "#" + std::to_string(id);
    (main ? frame.main : frame.dom) = identity;
    (main ? frame.main_id : frame.dom_id) = id;
    auto& event = Say(frame.host, Kind::Context, frame);
    event.main = main;
    event.context = id;
    event.identity = identity;
  }
  void EndContexts(Frame& frame, const std::string& host) {
    for (const bool main : {true, false}) {
      auto& identity = main ? frame.main : frame.dom;
      if (identity.empty()) continue;
      auto& event = Say(host, Kind::Destroyed, frame);
      event.context = main ? frame.main_id : frame.dom_id;
      event.identity = identity;
      identity.clear();
    }
  }
  void CloseSession(const std::string& session) {
    for (const auto& [child, parent] : std::map(parents))
      if (parent == session) CloseSession(child);
    if (!parents.contains(session)) return;
    Say(browser, {Kind::Detached, parents.at(session), "", "", session, false, 0, "", 0, 0});
    parents.erase(session);
    asked.erase(session);
  }
  // The frames inside a document that is going away. Chromium may or may not report each. Their
  // contexts are reported gone one by one, unless all of the session's are about to be.
  void DropChildren(const Frame& parent, bool reported, bool cleared = false) {
    for (auto& child : frames)
      if (child.alive && child.parent == parent.id) Drop(child, parent.host, reported, cleared);
  }
  void Drop(Frame& frame, const std::string& parent_host, bool reported, bool cleared = false) {
    DropChildren(frame, reported, cleared && frame.host == parent_host);
    if (reported) Say(parent_host, Kind::Remove, frame);
    if (frame.host != parent_host)
      CloseSession(frame.host);
    else if (!cleared)
      EndContexts(frame, parent_host);
    frame.alive = frame.crashed = frame.empty = false;
    frame.gone = true;
    frame.host.clear();
    frame.main.clear();
    frame.dom.clear();
    frame.committed = frame.document = frame.inserted = frame.closed = 0;
  }
  void Tree(const std::string& session, bool asked_for = false) {
    for (const auto& frame : frames) {
      if (!frame.alive || frame.host != session) continue;
      auto& event = Say(session, Kind::Tree, frame);
      event.document = frame.document;
      if (asked_for) event.move = 0;
    }
  }
  bool Local(const Frame& frame) { return frame.host == At(frame.parent).host; }
  // The first document of a frame takes over the window of the empty one if it is of the same
  // origin. Its contexts live on, and nothing is said of them.
  void CommitInWindow(Frame& frame) {
    auto& event = Say(frame.host, Kind::Navigated, frame);
    event.needs = strict ? frame.closed : 0;
    frame.committed = frame.document = event.serial;
    frame.empty = false;
  }
  void Commit(Frame& frame) {
    frame.empty = false;
    const bool local = Local(frame);
    if (local && strict) EndContexts(frame, frame.host);
    const auto before = frame;
    if (!local) Say(frame.host, Kind::Cleared, frame), frame.main.clear(), frame.dom.clear();
    auto& event = Say(frame.host, Kind::Navigated, frame);
    event.needs = strict ? frame.closed : 0;
    frame.committed = frame.document = event.serial;
    if (local && !strict) {
      auto old = before;
      EndContexts(old, frame.host);
      frame.main.clear();
      frame.dom.clear();
    }
    NewContext(frame, true);
  }
};

struct Step {
  std::string text;
  std::function<void(World&)> run;
};

// The pages' next moves.
std::vector<Step> Moves(const World& world) {
  std::vector<Step> steps;
  for (const bool reported : {true, false})
    if (world.frames[1].alive)
      steps.push_back(
          {std::string("the page navigates") + (reported ? "" : ", its frames unreported"),
           [reported](World& w) {
             auto& page = w.frames[0];
             w.DropChildren(page, reported, true);
             w.Say("", Kind::Cleared, page);
             page.main.clear();
             page.dom.clear();
             page.document = w.Say("", Kind::Navigated, page).serial;
             w.NewContext(page, true);
           }});
  if (world.keeps && world.kept.empty() && world.frames[1].alive &&
      // Chromium does not keep a page that lost a process.
      std::none_of(world.frames.begin(), world.frames.end(),
                   [](const auto& f) { return f.crashed; }))
    steps.push_back({"the page navigates, and is kept to go back to", [](World& w) {
                       w.kept = w.frames;
                       auto& page = w.frames[0];
                       w.DropChildren(page, false, true);
                       w.Say("", Kind::Cleared, page);
                       page.document = w.Say("", Kind::Navigated, page).serial;
                       if (w.strict) w.asked.erase("");
                       w.NewContext(page, true);
                     }});
  if (!world.kept.empty())
    steps.push_back(
        {"the page is restored", [](World& w) {
           auto& page = w.frames[0];
           w.DropChildren(page, false, true);
           auto back = std::exchange(w.kept, {});
           std::map<std::string, std::string> now{{"", ""}};
           for (size_t i = 0; i < back.size(); ++i) {
             auto& f = back[i];
             f.replaced = w.frames[i].replaced;
             // The other page can have had a frame in this place.
             if (!f.alive) f.id = w.frames[i].id, f.gone = w.frames[i].gone;
             f.committed = f.inserted = 0;
             if (!f.alive || now.contains(f.host)) {
               if (f.alive) f.host = now.at(f.host);
               continue;
             }
             // Every process other than the page's has a new session.
             const auto child = w.NewSession();
             const auto from = back[0].id == f.parent
                                   ? std::string()
                                   : std::find_if(back.begin(), back.end(), [&](const auto& other) {
                                       return other.id == f.parent;
                                     })->host;
             w.Say(w.browser, {Kind::Attached, from, f.id, f.parent, child, false, 0, "", 0, 0});
             w.parents[child] = from;
             w.next_context[child] = w.next_context[f.host];
             now[f.host] = child;
             f.host = child;
           }
           w.frames = std::move(back);
           const auto contexts = [&](const std::string& session) {
             for (auto f = w.frames.rbegin(); f != w.frames.rend(); ++f)
               for (const bool main : {false, true}) {
                 const auto& identity = main ? f->main : f->dom;
                 if (!f->alive || f->host != session || identity.empty()) continue;
                 auto& event = w.Say(session, Kind::Context, *f);
                 event.main = main;
                 event.context = main ? f->main_id : f->dom_id;
                 event.identity = identity;
               }
           };
           w.Say("", Kind::Cleared, w.frames[0]);
           contexts("");
           auto& event = w.Say("", Kind::Navigated, w.frames[0]);
           event.restored = true;
           w.frames[0].document = event.serial;
           // A frame can leave the page once the page is back.
           for (auto& f : w.frames)
             if (f.alive && f.host.empty()) f.committed = f.inserted = event.serial;
           for (const auto& [was, session] : now)
             if (!session.empty()) contexts(session);
         }});
  for (size_t i = 1; i < world.frames.size(); ++i) {
    const auto& frame = world.frames[i];
    const auto parent = std::find_if(world.frames.begin(), world.frames.end(),
                                     [&](const auto& f) { return f.id == frame.parent; });
    const auto add = [&](const std::string& text, std::function<void(World&, World::Frame&)> run) {
      steps.push_back({frame.id + " " + text, [i, run](World& w) { run(w, w.frames[i]); }});
    };
    if (!frame.alive) {
      if (parent->alive && !parent->crashed && !parent->main.empty())
        add(frame.gone ? "is followed by a new frame" : "is inserted", [](World& w, auto& f) {
          if (f.gone) {  // Chromium does not use a frame's id again.
            const auto before = f.id;
            f.id = f.id[0] + std::string(++f.replaced, '\'');
            for (auto& inside : w.frames)
              if (inside.parent == before) inside.parent = f.id;
            f.gone = false;
          }
          f.alive = f.empty = true;
          f.host = w.At(f.parent).host;
          f.inserted = f.committed = w.Say(f.host, Kind::FrameAttached, f).serial;
        });
      continue;
    }
    for (const bool reported : {true, false}) {
      const bool parent_of_some =
          std::any_of(world.frames.begin(), world.frames.end(),
                      [&](const auto& f) { return f.alive && f.parent == frame.id; });
      if (!reported && !parent_of_some) continue;
      const std::string how = reported ? "" : ", its frames unreported";
      // After a crash this is another process, reported by the same session.
      if (!frame.crashed || reported)
        add("navigates in its process" + how, [reported](World& w, auto& f) {
          w.DropChildren(f, reported, !w.Local(f));
          f.crashed = false;
          w.Commit(f);
        });
      if (frame.empty && !frame.main.empty())
        add("navigates in the window it has" + how, [reported](World& w, auto& f) {
          w.DropChildren(f, reported);
          w.CommitInWindow(f);
        });
      if (frame.host == parent->host && !frame.crashed)
        add("moves to a process of its own" + how, [reported](World& w, auto& f) {
          w.DropChildren(f, reported);
          const auto from = f.host;
          const auto child = w.NewSession();
          w.Say(w.browser, {Kind::Attached, from, f.id, f.parent, child, false, 0, "", 0,
                            w.strict ? f.committed : f.inserted});
          w.parents[child] = from;
          auto old = f;
          w.Say(from, Kind::Swap, f);
          w.EndContexts(old, from);
          f.host = child;
          f.main.clear();
          f.dom.clear();
          w.Commit(f);
        });
      if (frame.host != parent->host)
        add("comes back to its parent's process" + how, [reported](World& w, auto& f) {
          w.DropChildren(f, reported);
          w.CloseSession(f.host);
          const int closed = w.serial;
          f.crashed = false;
          f.host = w.At(f.parent).host;
          f.main.clear();
          f.dom.clear();
          w.Say(f.host, Kind::FrameAttached, f).needs = w.strict ? closed : 0;
          w.NewContext(f, true);  // Of the empty document it has until the commit.
          w.Commit(f);
        });
      add("is removed" + how, [reported](World& w, auto& f) {
        w.DropChildren(f, reported);
        w.Drop(f, w.At(f.parent).host, true);
      });
    }
    if (frame.host == parent->host && !frame.crashed)
      add("starts to leave and does not", [](World& w, auto& f) {
        const auto child = w.NewSession();
        w.Say(w.browser, {Kind::Attached, f.host, f.id, f.parent, child, false, 0, "", 0,
                          w.strict ? f.committed : f.inserted});
        w.parents[child] = f.host;
        w.CloseSession(child);
        f.closed = w.serial;
      });
    if (frame.host != parent->host && !frame.crashed)
      for (const bool lost : {true, false})
        add(lost ? "crashes, losing what it had to say" : "crashes", [lost](World& w, auto& f) {
          if (lost) w.renderers[f.host].clear();
          w.asked.erase(f.host);
          w.DropChildren(f, false);
          w.Say(f.host, Kind::Crashed, f);
          f.crashed = true;
          f.main.clear();
          f.dom.clear();
        });
    if (frame.empty && frame.main.empty())
      add("has a script look into its empty document",
          [](World& w, auto& f) { w.NewContext(f, true); });
    if (!frame.main.empty() && frame.dom.empty())
      add("gets the engine's DOM world", [](World& w, auto& f) { w.NewContext(f, false); });
    if (frame.host != parent->host && !frame.crashed)
      add("has its session answer with its frame tree", [](World& w, auto& f) { w.Tree(f.host); });
  }
  return steps;
}

// The reports that can reach the engine next.
std::vector<Step> Arrivals(const World& world) {
  std::vector<Step> steps;
  const auto waiting = [&](int serial) {
    if (!serial) return false;
    const auto in = [&](const auto& queue) {
      return std::any_of(queue.begin(), queue.end(),
                         [&](const auto& e) { return e.serial == serial; });
    };
    return in(world.browser) || std::any_of(world.renderers.begin(), world.renderers.end(),
                                            [&](const auto& r) { return in(r.second); });
  };
  if (!world.browser.empty() && !waiting(world.browser.front().needs))
    steps.push_back({"  " + world.browser.front().Text(), [](World& w) {
                       const auto event = w.browser.front();
                       w.browser.pop_front();
                       if (event.kind == Kind::Attached) {
                         w.live.insert(event.child);
                         if (!w.engine.frames().contains(event.frame) &&
                             w.parents.contains(event.child))
                           w.asked.insert(event.child);
                       }
                       auto parents = w.parents;
                       Deliver(w.engine, w.told, parents, event);
                       if (event.kind == Kind::Detached) {
                         w.live.erase(event.child);
                         w.renderers.erase(event.child);
                       }
                     }});
  for (const auto& [session, queue] : world.renderers)
    if (!queue.empty() && world.live.contains(session) && !waiting(queue.front().needs))
      steps.push_back({"  " + queue.front().Text(), [session = session](World& w) {
                         const auto event = w.renderers[session].front();
                         w.renderers[session].pop_front();
                         if (w.loses_iframes && event.kind == Kind::Context)
                           if (const auto f = w.engine.frames().find(event.frame);
                               f != w.engine.frames().end())
                             f->second.session = event.session;
                         Deliver(w.engine, w.told, w.parents, event);
                         if (event.restored) w.asked.insert("");
                         if (event.kind == Kind::Navigated || event.kind == Kind::Tree ||
                             event.kind == Kind::FrameAttached)
                           for (const auto& child : w.engine.Unreported())
                             if (w.parents.contains(child)) w.asked.insert(child);
                       }});
  for (const auto& session : world.asked)
    steps.push_back(
        {"  " + (session.empty() ? std::string("page") : session) + " answers with its frame tree",
         [session](World& w) {
           w.asked.erase(session);
           w.Tree(session, true);
         }});
  return steps;
}

std::string Name(const std::string& session) { return session.empty() ? "the page" : session; }

// Always true, whatever is still on its way.
std::string Broken(const Ownership& engine, const Told& told) {
  for (const auto& [id, frame] : engine.frames()) {
    // In a restored page a session that opens late can be taken for one of the page's, until it
    // closes. Unsettled makes sure that it does.
    if (told.removed.contains(id) && frame.placed)
      return id + " is known although it was reported removed";
    if (told.away.contains(id)) return id + " is known although the document it was in is gone";
    const auto opened = std::find_if(told.open.begin(), told.open.end(),
                                     [&](const auto& row) { return row.second == id; });
    const auto& owner = opened == told.open.end() ? frame.holder : opened->first;
    if (frame.session != owner)
      return id + " is " + Name(owner) + "'s, but the engine asks " + Name(frame.session);
    for (const bool main : {true, false}) {
      const auto& identity = main ? frame.context_identity : frame.utility_identity;
      const auto name = main ? " main context " : " DOM context ";
      if (main ? frame.context : frame.utility_context) {
        const auto known = told.contexts.find(identity);
        if (known == told.contexts.end())
          return id + " uses" + name + identity + ", which was reported gone";
        if (known->second.frame != id || known->second.session != frame.session)
          return id + " uses" + name + identity + " with the session of " + Name(frame.session);
      } else {
        for (const auto& [lost, of] : told.contexts)
          if (of.frame == id && of.session == frame.session && of.main == main)
            return id + " does not use its" + name + lost;
      }
    }
  }
  return "";
}

// True once everything sent has arrived.
std::string Unsettled(const World& world) {
  if (world.Behind()) return "a report waits for one that never comes";
  if (world.engine.aside()) return "contexts of another session are still kept";
  for (const auto& truth : world.frames) {
    const auto found = world.engine.frames().find(truth.id);
    // Of a page that was restored, one that crashed before it was asked about.
    if (truth.crashed && found == world.engine.frames().end()) continue;
    if ((found != world.engine.frames().end()) != truth.alive)
      return truth.id + (truth.alive ? " is missing" : " is still known after it was removed");
    if (!truth.alive) continue;
    const auto& frame = found->second;
    const auto document = world.told.documents.find(truth.id);
    // What a process had not reported before it crashed is never known.
    if (world.strict && !truth.crashed &&
        (document == world.told.documents.end() ? 0 : document->second) != truth.document)
      return truth.id + " has another document than the engine was told of";
    if (frame.crashed != truth.crashed)
      return truth.id + (truth.crashed ? " crashed unnoticed" : " is thought to have crashed");
    if (frame.session != truth.host)
      return truth.id + " belongs to " + Name(truth.host) + ", but the engine asks " +
             Name(frame.session);
    if ((frame.context ? frame.context_identity : "") != truth.main)
      return truth.id + " has main context '" + truth.main + "', but the engine has '" +
             (frame.context ? frame.context_identity : "") + "'";
    if ((frame.utility_context ? frame.utility_identity : "") != truth.dom)
      return truth.id + " has DOM context '" + truth.dom + "', but the engine has '" +
             (frame.utility_context ? frame.utility_identity : "") + "'";
  }
  return "";
}

// Everything that decides what can happen next and whether it is right, and nothing else, so that
// two worlds with one key have the same future. Sessions, contexts and frames that nothing
// mentions any more are left out and the rest are numbered in order: names do not matter, only
// which are the same. That makes the worlds finite in number however many moves there are.
std::string Key(const World& w, bool count_moves) {
  std::map<int, int> place, move;  // Of the reports on their way: their serials and moves.
  const auto each = [&](const auto& visit) {
    for (const auto& e : w.browser) visit(e);
    for (const auto& [session, queue] : w.renderers)
      for (const auto& e : queue) visit(e);
  };
  each([&](const Event& e) { place[e.serial], move[e.move]; });
  int n = 0;
  for (auto& [serial, at] : place) at = ++n;
  n = 0;
  for (auto& [number, at] : move) at = number ? ++n : 0;
  // A report that arrived, or was lost, holds nothing back.
  const auto waits = [&](int serial) {
    const auto found = place.find(serial);
    return std::to_string(found == place.end() ? 0 : found->second);
  };
  std::string raw = w.engine.Describe();
  const auto put = [&](const std::string& s) { raw += s + ' '; };
  put("\ntold");
  for (const auto& [child, id] : w.told.open) put(child + " " + id);
  // By number: as text, the tenth context comes before the ninth.
  std::map<std::pair<std::string, int>, std::string> contexts_told;
  for (const auto& [id, of] : w.told.contexts)
    contexts_told[{of.session, std::stoi(id.substr(id.find('#') + 1))}] =
        id + " " + of.frame + " " + of.session + (of.main ? " m" : " d");
  for (const auto& [number, text] : contexts_told) put(text);
  put("\nopen");
  for (const auto& id : w.live) put(id);
  for (const auto& [child, parent] : w.parents) put(child + " " + parent);
  for (const auto& id : w.asked) put("asked " + id);
  // Whether an answer is about the document its frame has now, and the one it comes back with.
  const auto current = [&](const Event& e) -> std::string {
    if (e.kind != Kind::Tree) return "";
    const auto has = [&](const std::vector<World::Frame>& frames) {
      return std::any_of(frames.begin(), frames.end(), [&](const auto& f) {
        return f.alive && f.id == e.frame && f.document == e.document;
      });
    };
    return std::string(has(w.frames) ? " =" : " !") + (has(w.kept) ? " =" : " !");
  };
  const auto queue = [&](const std::string& session, const std::deque<Event>& reports) {
    if (reports.empty()) return;
    put("\nqueue " + session);
    for (const auto& e : reports)
      put("\n" + std::to_string(static_cast<int>(e.kind)) + (e.main ? "m " : "d ") +
          waits(e.serial) + "," + waits(e.needs) +
          (count_moves ? "" : "," + std::to_string(move.at(e.move))) + " " + e.session + " " +
          e.frame + " " + e.parent + " " + e.child + " " + e.identity +
          (e.restored ? " restored" : "") + current(e));
  };
  queue("browser", w.browser);
  for (const auto& [session, reports] : w.renderers) queue(session, reports);

  // Whether the engine was told of the document that a frame has.
  const auto told_of = [&](const World::Frame& f) -> std::string {
    if (!f.alive) return "";
    const auto known = w.told.documents.find(f.id);
    return (known == w.told.documents.end() ? 0 : known->second) == f.document ? " =" : " !";
  };
  // A page that is kept comes back as it was.
  for (const auto& f : w.kept)
    if (f.alive) {
      put("\nkept " + f.id + (f.empty ? " empty " : " ") + f.host + " " + f.main + " " + f.dom +
          " " + waits(f.closed) + told_of(f));
    }
  const auto split = [](const std::string& text, const auto& visit) {
    for (size_t i = 0; i < text.size();) {
      const auto end = std::min(text.find_first_of(" \n", i), text.size());
      visit(text.substr(i, end - i), end < text.size() ? text[end] : ' ');
      i = end + 1;
    }
  };
  std::set<std::string> mentioned;
  split(raw, [&](const std::string& word, char) { mentioned.insert(word); });
  for (const auto& f : w.frames)
    if (f.alive) mentioned.insert(f.id);
  put("\nremoved");
  for (const auto& id : w.told.removed)
    if (mentioned.contains(id)) put(id);
  put("\naway");
  for (const auto& id : w.told.away)
    if (mentioned.contains(id)) put(id);
  for (size_t i = 0; i < w.frames.size(); ++i) {
    const auto& f = w.frames[i];
    put("\nframe " + std::to_string(i));
    // A frame whose id nothing mentions is as good as one that never was.
    if (!f.alive && !mentioned.contains(f.id)) continue;
    put(f.id + (f.alive ? " alive" : " gone") + (f.empty ? " empty" : "") +
        (f.crashed ? " crashed " : " ") + f.host + " " + f.main + " " + f.dom + " " +
        waits(f.committed) + "," + waits(f.document) + "," + waits(f.inserted) + "," +
        waits(f.closed) + told_of(f));
  }

  // Number the names. Context 7 of session S03 is S03#7; a frame A that was replaced twice, A''.
  std::map<std::string, std::string> names;
  std::map<std::string, std::set<int>> contexts;
  std::map<char, std::set<size_t>> generations;
  const auto session = [](const std::string& word) {
    return word.size() > 1 && word[0] == 'S' &&
           word.find_first_not_of("0123456789", 1) == word.npos;
  };
  const auto frame = [](const std::string& word) {
    return !word.empty() && (word[0] == 'A' || word[0] == 'B') &&
           word.find_first_not_of('\'', 1) == word.npos;
  };
  split(raw, [&](const std::string& word, char) {
    const auto hash = word.find('#');
    if (hash != word.npos) {
      contexts[word.substr(0, hash)].insert(std::stoi(word.substr(hash + 1)));
      if (session(word.substr(0, hash))) names[word.substr(0, hash)];
    } else if (session(word)) {
      names[word];
    } else if (frame(word)) {
      generations[word[0]].insert(word.size());
    }
  });
  n = 0;
  for (auto& [name, is] : names) is = "S" + std::to_string(++n);
  for (const auto& [host, ids] : contexts) {
    n = 0;
    const auto known = names.find(host);
    const auto is = known == names.end() ? host : known->second;
    for (const int id : ids)
      names[host + "#" + std::to_string(id)] = is + "#" + std::to_string(++n);
  }
  for (const auto& [letter, sizes] : generations) {
    n = 0;
    for (const auto size : sizes)
      names[letter + std::string(size - 1, '\'')] = letter + std::to_string(++n);
  }
  std::string key, number;
  if (count_moves) key = std::to_string(w.actions) + '\n';
  split(raw, [&](const std::string& word, char separator) {
    // The class keeps a context's number next to its name, which has it too.
    if (!number.empty()) {
      const auto hash = word.find('#');
      key += hash != word.npos && word.substr(hash + 1) == number ? "=" : number;
      key += ' ';
      number.clear();
    }
    if (separator == ' ' && !word.empty() && word != "0" &&
        word.find_first_not_of("0123456789") == word.npos) {
      number = word;
      return;
    }
    const auto named = names.find(word);
    key += named == names.end() ? word : named->second;
    key += separator;
  });
  return key + number;
}

struct Result {
  size_t states = 0, settled = 0, merged = 0, wrongly_merged = 0;
  size_t walks = 0, steps = 0;  // Of walks. Their states are the different ones they came to.
  std::map<std::string, std::string> failures;
};
std::string Shape(std::string why) {
  for (auto& c : why)
    if (c >= '0' && c <= '9') c = 'n';
  return why;
}
// moves: how many the pages make. 0 is any number, and then behind is how many of them the engine
// may not have heard all of when another starts.
struct Size {
  int frames, moves, behind;
  bool strict, nested;
};
// What is wrong with a world, if anything, and what can happen in it.
struct Future {
  std::string why;
  bool settled = false;
  std::vector<Step> steps;
  size_t arrivals = 0;  // So many of the steps, the first ones, are reports that arrive.
  Future(const World& world, const Size& size) : why(Broken(world.engine, world.told)) {
    if (!why.empty()) return;
    steps = Arrivals(world);
    arrivals = steps.size();
    settled = steps.empty();
    if (settled) why = Unsettled(world);
    if (!why.empty()) return;
    if (size.moves ? world.actions < size.moves : world.Behind() < static_cast<size_t>(size.behind))
      for (auto& move : Moves(world))
        steps.push_back({move.text, [run = move.run](World& w) {
                           ++w.actions;
                           run(w);
                         }});
  }
};
// 128 bits of a key: the chance that any two of ten million worlds share them is below 1e-24.
using Print = std::pair<size_t, size_t>;
struct PrintHash {
  size_t operator()(const Print& print) const { return print.first; }
};
Print Of(const std::string& key) {
  const std::hash<std::string> hash;
  return {hash(key), hash("again " + key)};
}
// check_key: also make sure that worlds taken to be the same are. What can happen in each must
// lead to the same worlds; then so does all that can happen after it.
World Start(const Size& size, bool loses_iframes) {
  World start;
  start.frames.push_back(
      {"main", "", true, false, false, false, "", "page#1", "", 1, 0, 0, 0, 0, 0});
  start.next_context[""] = 1;
  start.engine.Reported(Report::Tree, "main", "", "");
  start.engine.ContextCreated({"main", true, 1, "page#1", ""}, "");
  start.told.contexts["page#1"] = {"main", "", true};
  start.strict = size.strict;
  start.loses_iframes = loses_iframes;
  const char* names[] = {"A", "B"};
  for (int i = 0; i < size.frames; ++i) {
    World::Frame f;
    f.id = names[i];
    f.parent = i && size.nested ? names[i - 1] : "main";
    start.frames.push_back(f);
  }
  return start;
}
Result Explore(const Size& size, bool loses_iframes = false, bool check_key = false,
               bool progress = false) {
  const World start = Start(size, loses_iframes);
  const auto key = [&](const World& world) { return Key(world, size.moves > 0); };
  struct Node {
    uint32_t parent;
    std::string text;
  };
  std::vector<Node> nodes{{0, "start"}};
  std::vector<std::pair<uint32_t, World>> front, next;
  front.emplace_back(0, start);
  std::unordered_set<Print, PrintHash> seen{Of(key(start))};
  std::unordered_map<Print, std::string, PrintHash> leads;
  std::vector<std::pair<Print, std::string>> merged;
  // Where a world leads: what is wrong with it, or the worlds after it.
  const auto after_it = [&](const World& world, const Future& future) {
    std::set<Print> prints;
    for (const auto& step : future.steps) {
      World after = world;
      step.run(after);
      prints.insert(Of(key(after)));
    }
    std::string text = Shape(future.why);
    for (const auto& [a, b] : prints) text += " " + std::to_string(a) + "," + std::to_string(b);
    return std::to_string(std::hash<std::string>()(text));
  };
  Result result;
  while (!front.empty()) {
    next.clear();
    for (auto& [at, world] : front) {
      ++result.states;
      const Future future(world, size);
      result.settled += future.settled;
      if (check_key) leads[Of(key(world))] = after_it(world, future);
      if (!future.why.empty()) {
        std::vector<std::string> path;
        for (uint32_t n = at; n; n = nodes[n].parent) path.push_back(nodes[n].text);
        std::string text;
        for (auto it = path.rbegin(); it != path.rend(); ++it) text += *it + "\n";
        result.failures.try_emplace(Shape(future.why), text + "=> " + future.why + "\n");
        continue;
      }
      for (const auto& step : future.steps) {
        World after = world;
        step.run(after);
        const auto print = Of(key(after));
        if (!seen.insert(print).second) {
          if (check_key) merged.emplace_back(print, after_it(after, Future(after, size)));
          continue;
        }
        nodes.push_back({at, step.text});
        next.emplace_back(static_cast<uint32_t>(nodes.size() - 1), std::move(after));
      }
    }
    front.swap(next);
    if (progress) std::fprintf(stderr, "%zu states, %zu next\n", result.states, front.size());
  }
  for (const auto& [print, to] : merged)
    if (leads.at(print) != to) ++result.wrongly_merged;
  result.merged = merged.size();
  if (result.wrongly_merged)
    result.failures["merged"] = std::to_string(result.wrongly_merged) + " of " +
                                std::to_string(result.merged) +
                                " worlds were taken to be the same as one with another future\n";
  return result;
}

// ---- Random walks, for sizes with more situations than can all be visited.

struct Dice {
  uint64_t state;
  explicit Dice(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ULL + 1) {}
  size_t operator()(size_t below) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<size_t>((state >> 11) % below);
  }
};
// How readily each thing happens in one walk. A walk that chooses evenly among all that can happen
// is like every other: no process falls far behind another, and the engine has heard nearly all
// of a move when the next one starts. So a walk leans its own way, and can change its mind.
struct Leanings {
  size_t moves = 1;
  // Each process whose reports are on their way. 0: they arrive when nothing else can happen.
  std::map<std::string, size_t> sources;
  void Draw(Dice& dice) {
    static constexpr size_t kMoves[] = {1, 1, 4, 16};
    moves = kMoves[dice(4)];
    sources.clear();
  }
  // The source of a report is what its text has before the colon.
  size_t For(const std::string& text, Dice& dice) {
    static constexpr size_t kHow[] = {0, 1, 1, 4, 16};
    const auto [known, is_new] = sources.try_emplace(text.substr(0, text.find(':')), 0);
    if (is_new) known->second = kHow[dice(5)];
    return known->second;
  }
};
// Takes the steps of a path by what they are called, leaving out what cannot happen, then lets
// everything arrive, and says what is wrong. A path can be followed after steps were taken out.
std::string Follow(const World& start, const Size& size, const std::vector<std::string>& path,
                   std::vector<std::string>* taken = nullptr) {
  World world = start;
  for (size_t at = 0;;) {
    const Future future(world, size);
    if (!future.why.empty()) return future.why;
    const Step* step = nullptr;
    for (; at < path.size() && !step; ++at)
      for (const auto& one : future.steps)
        if (one.text == path[at]) step = &one;
    if (!step && !future.arrivals) return "";
    if (!step) step = &future.steps[0];
    if (taken) taken->push_back(step->text);
    step->run(world);
  }
}
// seconds: stop then, however many walks were asked for. even: every walk chooses evenly.
Result Wander(const Size& size, size_t walks, uint64_t seed, bool loses_iframes = false,
              double seconds = 0, bool even = false) {
  const World start = Start(size, loses_iframes);
  const auto began = std::chrono::steady_clock::now();
  Dice dice(seed);
  Result result;
  std::unordered_set<Print, PrintHash> seen{Of(Key(start, size.moves > 0))};
  for (; result.walks < walks; ++result.walks) {
    if (seconds && std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() >
                       seconds)
      break;
    World world = start;
    std::vector<std::string> path;
    Leanings leanings;
    leanings.Draw(dice);
    const bool evenly = even || !dice(4);
    // About once in so many steps it leans another way: what was held back arrives all at once.
    const size_t turn = dice(2) ? 0 : size_t{8} << dice(4);
    // With any number of moves, the pages rest after so many steps and everything arrives.
    const size_t length = size_t{16} << dice(4);
    std::string why;
    for (;;) {
      const Future future(world, size);
      why = future.why;
      if (!why.empty()) break;
      const size_t count = path.size() < length ? future.steps.size() : future.arrivals;
      if (!count) break;
      if (turn && !dice(turn)) leanings.Draw(dice);
      std::vector<size_t> weights(count, 1);
      size_t all = 0;
      if (!evenly)
        for (size_t i = 0; i < count; ++i)
          all += weights[i] =
              i < future.arrivals ? leanings.For(future.steps[i].text, dice) : leanings.moves;
      if (!all) weights.assign(count, 1), all = count;
      size_t pick = 0;
      for (size_t at = dice(all); at >= weights[pick]; ++pick) at -= weights[pick];
      path.push_back(future.steps[pick].text);
      future.steps[pick].run(world);
      ++result.steps;
      result.states += seen.insert(Of(Key(world, size.moves > 0))).second;
    }
    result.settled += why.empty();
    const auto shape = Shape(why);
    if (why.empty() || result.failures.contains(shape)) continue;
    // One pass forward, and again from the start as long as a pass drops something.
    for (size_t i = 0, dropped = 0; i < path.size() || dropped;) {
      if (i >= path.size()) {
        i = dropped = 0;
        continue;
      }
      auto shorter = path;
      shorter.erase(shorter.begin() + static_cast<long>(i));
      if (Shape(Follow(start, size, shorter)) == shape) {
        path = std::move(shorter);
        ++dropped;
      } else {
        ++i;
      }
    }
    std::vector<std::string> taken;
    why = Follow(start, size, path, &taken);
    std::string text;
    for (const auto& step : taken) text += step + "\n";
    result.failures.emplace(shape, text + "=> " + why + "\n   walk " +
                                       std::to_string(result.walks + 1) + " of seed " +
                                       std::to_string(seed) + "\n");
  }
  return result;
}

// Recordings of real pages (record.py), several to a file.
Event Parse(const std::string& line) {
  std::istringstream in(line);
  std::string kind, session;
  const auto word = [&] {
    std::string text;
    in >> text;
    return text == "-" ? std::string() : text;
  };
  in >> kind;
  session = word();
  Event e{Kind::Cleared, session, "", "", "", false, 0, "", 0, 0};
  if (kind == "attached") {
    e.kind = Kind::Attached;
    e.child = word();
    e.frame = word();
    e.parent = word();
  } else if (kind == "detached") {
    e.kind = Kind::Detached;
    e.child = word();
  } else if (kind == "frame-attached" || kind == "navigated") {
    e.kind = kind == "navigated" ? Kind::Navigated : Kind::FrameAttached;
    e.frame = word();
    e.parent = word();
    word();
    e.restored = word() == "BackForwardCacheRestore";
  } else if (kind == "frame-swap" || kind == "frame-remove") {
    e.kind = kind == "frame-swap" ? Kind::Swap : Kind::Remove;
    e.frame = word();
  } else if (kind == "context") {
    e.kind = Kind::Context;
    e.frame = word();
    e.main = word() == "main";
    e.context = std::stoi(word());
    e.identity = word();
  } else if (kind == "context-destroyed") {
    e.kind = Kind::Destroyed;
    e.context = std::stoi(word());
    e.identity = word();
  } else if (kind == "tree") {
    e.kind = Kind::Tree;
    e.frame = word();
    e.parent = word();
  } else if (kind == "crashed") {
    e.kind = Kind::Crashed;
  } else if (kind != "contexts-cleared") {
    std::fprintf(stderr, "Unknown recorded event: %s\n", line.c_str());
    std::exit(1);
  }
  return e;
}

// What the recordings show of the orders the explorer assumes. late_*: about a frame that has a
// child session, from the session it was opened from.
struct Evidence {
  int compared = 0, restored = 0, in_window = 0;
  int recordings = 0, events = 0, attached = 0, unknown_attached = 0, late_commits = 0,
      late_contexts = 0, late_dom = 0, late_swaps = 0, closed = 0, after_closed = 0, called_off = 0,
      returned = 0, early_returns = 0, crashed = 0, removed = 0, removed_open = 0, reused = 0;
};
std::string Replay(const std::vector<std::string>& lines, Evidence& seen) {
  Ownership engine;
  Told told;
  std::map<std::string, std::string> parents;
  std::set<std::string> known, removed, closed, swapped;
  ++seen.recordings;
  // What the engine that was recorded had made of the events so far. It is a line of its own
  // where it changed: "engine", and for each frame its parent, session and contexts.
  std::set<std::string> theirs;
  std::map<std::string, std::string> early;  // Sessions of frames not known yet.
  const auto ours = [&] {
    const auto or_none = [](const std::string& s) { return s.empty() ? "-" : s; };
    std::set<std::string> rows;
    for (const auto& [id, f] : engine.frames())
      rows.insert(id + "," + or_none(f.parent) + "," + or_none(f.session) + "," +
                  or_none(f.context_identity) + "," + or_none(f.utility_identity) + "," +
                  (f.crashed ? "crashed" : "-"));
    return rows;
  };
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i].starts_with("engine")) continue;
    const auto e = Parse(lines[i]);
    ++seen.events;
    if (closed.contains(e.session)) ++seen.after_closed;
    const auto child = std::find_if(told.open.begin(), told.open.end(), [&](const auto& row) {
      return row.second == e.frame && parents.at(row.first) == e.session;
    });
    const bool late = !e.frame.empty() && e.kind != Kind::Attached && child != told.open.end();
    if (late && e.kind == Kind::Navigated) ++seen.late_commits;
    if (e.kind == Kind::Navigated && !e.restored &&
        std::any_of(told.contexts.begin(), told.contexts.end(), [&](const auto& row) {
          return row.second.main && row.second.frame == e.frame && row.second.session == e.session;
        }))
      ++seen.in_window;
    if (late && e.kind == Kind::Context) ++(e.main ? seen.late_contexts : seen.late_dom);
    if (late && e.kind == Kind::Swap) ++seen.late_swaps, swapped.insert(child->first);
    if (e.kind == Kind::Attached) {
      ++seen.attached;
      if (!engine.frames().contains(e.frame)) early[e.child] = e.frame;
      parents[e.child] = e.session;
    }
    if (e.kind == Kind::Detached) {
      ++seen.closed;
      closed.insert(e.child);
      if (!swapped.contains(e.child) && known.contains(told.open[e.child])) ++seen.called_off;
    }
    if (e.kind == Kind::FrameAttached) {
      if (removed.contains(e.frame)) ++seen.reused;
      if (known.contains(e.frame)) ++(late ? seen.early_returns : seen.returned);
      known.insert(e.frame);
    }
    if (e.kind == Kind::Crashed) ++seen.crashed;
    if (e.restored) ++seen.restored;
    if (e.kind == Kind::Remove) {
      ++seen.removed;
      if (late) ++seen.removed_open;
      removed.insert(e.frame);
      known.erase(e.frame);
    }
    Deliver(engine, told, parents, e);
    if (const auto why = Broken(engine, told); !why.empty())
      return "line " + std::to_string(i + 1) + " (" + lines[i] + "): " + why;
    // A frame's session opens before the frame is known only in a page that is being restored.
    std::erase_if(early, [&](const auto& row) { return engine.frames().contains(row.second); });
    size_t next = i + 1;
    // An answer has a line for each frame, and what the engine made of it comes after them.
    if (next < lines.size() && e.kind == Kind::Tree && lines[next].starts_with("tree")) continue;
    if (next < lines.size() && lines[next].starts_with("engine")) {
      theirs.clear();
      std::istringstream in(lines[next].substr(6));
      for (std::string row; in >> row;) theirs.insert(row);
    }
    if (theirs.empty()) continue;
    ++seen.compared;
    if (ours() != theirs) {
      std::string text = "line " + std::to_string(i + 1) + " (" + lines[i] + "): the engine has";
      for (const auto& row : theirs) text += " " + row;
      text += ", the test";
      for (const auto& row : ours()) text += " " + row;
      return text;
    }
  }
  seen.unknown_attached += static_cast<int>(early.size());
  return "";
}

// The state of one frame as the engine has it.
struct View {
  bool known = false, crashed = false;
  std::string session, main, dom;
  size_t aside = 0;
  static View Of(const Ownership& engine, const std::string& id) {
    View view;
    view.aside = engine.aside();
    const auto found = engine.frames().find(id);
    if (found == engine.frames().end()) return view;
    const auto& f = found->second;
    return {true,
            f.crashed,
            f.session,
            f.context ? f.context_identity : "",
            f.utility_context ? f.utility_identity : "",
            view.aside};
  }
};
std::string Outcome(const View& was, const View& is) {
  std::vector<std::string> said;
  if (was.known && !is.known) said.push_back("frame removed");
  if (!was.known && is.known) said.push_back("frame known, asked through " + Name(is.session));
  if (was.known && is.known && was.session != is.session)
    said.push_back("now asked through " + Name(is.session));
  const auto context = [&](const std::string& before, const std::string& after, const char* name) {
    if (before == after || !is.known) return;
    if (after.empty())
      said.push_back(name + std::string(" context gone"));
    else
      said.push_back("uses " + std::string(name) + " context `" + after + "`");
  };
  context(was.main, is.main, "main");
  context(was.dom, is.dom, "DOM");
  if (is.known && is.crashed != was.crashed)
    said.push_back(is.crashed ? "marked crashed" : "no longer crashed");
  if (is.aside > was.aside) said.push_back("context kept, not used");
  if (is.aside < was.aside && is.main == was.main) said.push_back("kept context dropped");
  std::string text;
  for (const auto& part : said) text += (text.empty() ? "" : ", ") + part;
  return text.empty() ? "nothing" : text;
}

Event Of(Kind kind, const std::string& session, const std::string& frame) {
  return {kind, session, frame, "main", "", false, 0, "", 0, 0};
}
Event Opens(const std::string& child, const std::string& frame) {
  return {Kind::Attached, "", frame, "main", child, false, 0, "", 0, 0};
}
Event PageNavigates(bool restored) {
  auto event = Of(Kind::Navigated, "", "main");
  event.parent.clear();
  event.restored = restored;
  return event;
}
Event Closes(const std::string& child) {
  return {Kind::Detached, "", "", "", child, false, 0, "", 0, 0};
}
Event Context(const std::string& session, bool main, int id, Kind kind = Kind::Context) {
  return {kind, session, "A", "",
          "",   main,    id,  (session.empty() ? "page" : session) + "#" + std::to_string(id),
          0,    0};
}

// Runs the events through the class the engine uses.
struct Run {
  Ownership engine;
  Told told;
  std::map<std::string, std::string> parents;
  Run() { engine.Reported(Report::Tree, "main", "", ""); }
  void Take(const Event& e) {
    if (e.kind == Kind::Attached) parents[e.child] = e.session;
    Deliver(engine, told, parents, e);
  }
};

// Orders that only searches too long to run each time have found to go wrong.
std::string Found() {
  const auto inside = [](Event event) {
    event.parent = "A";
    return event;
  };
  auto nested = inside(Opens("S2", "B"));
  const auto tree = inside(Of(Kind::Tree, "S2", "B"));
  auto deeper = nested;
  deeper.session = "S1";
  const std::vector<std::pair<std::string, std::vector<Event>>> orders{
      {"a frame of a restored page leaves, and the session of one inside it answers late",
       {Of(Kind::FrameAttached, "", "A"), PageNavigates(false), PageNavigates(true),
        Of(Kind::Tree, "", "A"), nested, tree, Of(Kind::Swap, "", "A"), tree}},
      {"a frame of a restored page crashes, and the session of one inside it answers late",
       {PageNavigates(false), Opens("S1", "A"), deeper, PageNavigates(true),
        Of(Kind::Tree, "S1", "A"), tree, Of(Kind::Crashed, "S1", "A"), tree}}};
  for (const auto& [name, events] : orders) {
    Run run;
    for (const auto& event : events) {
      run.Take(event);
      if (const auto why = Broken(run.engine, run.told); !why.empty())
        return name + ": " + event.Text() + ": " + why;
    }
    if (run.engine.frames().contains("B")) return name + ": B is still known";
  }
  return "";
}

void Require(const Run& run, const Event& e) {
  const auto why = Broken(run.engine, run.told);
  if (why.empty()) return;
  std::printf("%s: %s\n", e.Text().c_str(), why.c_str());
  std::exit(1);
}

std::string Pad(const std::string& text, size_t width) {
  return text + std::string(width > text.size() ? width - text.size() : 0, ' ');
}
std::string Table(const std::vector<std::vector<std::string>>& rows) {
  std::vector<size_t> widths(rows[0].size(), 3);
  for (const auto& row : rows)
    for (size_t i = 0; i < row.size(); ++i) widths[i] = std::max(widths[i], row[i].size());
  std::string text;
  for (size_t r = 0; r < rows.size(); ++r) {
    for (size_t i = 0; i < rows[r].size(); ++i) text += "| " + Pad(rows[r][i], widths[i]) + " ";
    text += "|\n";
    if (r) continue;
    for (const auto width : widths) text += "| " + std::string(width, '-') + " ";
    text += "|\n";
  }
  return text + "\n";
}

std::string Outcomes() {
  const std::vector<Event> page{Of(Kind::FrameAttached, "", "A"), Context("", true, 1)};
  const auto with = [](std::vector<Event> events, std::vector<Event> more) {
    events.insert(events.end(), more.begin(), more.end());
    return events;
  };
  const auto moved = with(page, {Opens("S1", "A")});
  const auto left = with(moved, {Of(Kind::Navigated, "S1", "A"), Context("S1", true, 1),
                                 Of(Kind::Swap, "", "A"), Context("", true, 1, Kind::Destroyed)});
  const std::vector<std::pair<std::string, std::vector<Event>>> states{
      {"The page has not reported the frame", {}},
      {"The frame is in the page's process, with main context `page#1`", page},
      {"Child session S1 has just opened for the frame", moved},
      {"The frame has moved to S1, with main context `S1#1`", left},
      {"S1 has closed", with(left, {Closes("S1")})},
      {"The page has reported the frame removed; S1 is still open",
       with(left, {Of(Kind::Remove, "", "A")})}};
  std::string text;
  for (const auto& [name, events] : states) {
    Run base;
    for (const auto& e : events) base.Take(e);
    std::vector<std::vector<std::string>> rows{{"Report", "From the page", "From S1"}};
    const auto outcome = [&](const Event& e) {
      auto run = base;
      const auto was = View::Of(run.engine, "A");
      run.Take(e);
      Require(run, e);
      return Outcome(was, View::Of(run.engine, "A"));
    };
    // A session says nothing about a frame it reported removed, and nothing once it is closed.
    const bool open = base.told.open.contains("S1"), removed = base.told.removed.contains("A");
    const auto row = [&](const std::string& report, auto&& make) {
      rows.push_back({report, removed ? "cannot happen" : outcome(make(std::string())),
                      open ? outcome(make(std::string("S1"))) : "cannot happen"});
    };
    row("`Page.frameAttached`", [](auto s) { return Of(Kind::FrameAttached, s, "A"); });
    row("`Page.frameNavigated`", [](auto s) { return Of(Kind::Navigated, s, "A"); });
    row("`Page.getFrameTree` entry", [](auto s) { return Of(Kind::Tree, s, "A"); });
    row("main context created", [](auto s) { return Context(s, true, 7); });
    row("DOM context created", [](auto s) { return Context(s, false, 8); });
    row("main context destroyed", [](auto s) { return Context(s, true, 1, Kind::Destroyed); });
    row("contexts cleared", [](auto s) { return Of(Kind::Cleared, s, ""); });
    rows.push_back({"`Inspector.targetCrashed`", "not handled here",
                    open ? outcome(Of(Kind::Crashed, "S1", "")) : "cannot happen"});
    row("`Page.frameDetached`, swap", [](auto s) { return Of(Kind::Swap, s, "A"); });
    row("`Page.frameDetached`, remove", [](auto s) { return Of(Kind::Remove, s, "A"); });
    rows.push_back({"S1 closes", open ? outcome(Closes("S1")) : "cannot happen", ""});
    text += "### " + name + "\n\n" + Table(rows);
  }
  return text;
}

std::string Stories() {
  const std::vector<std::pair<std::string, std::vector<Event>>> stories{
      {"A frame moves to a process of its own, and the page's process is late to speak",
       {Of(Kind::FrameAttached, "", "A"), Context("", true, 1), Opens("S1", "A"),
        Of(Kind::Cleared, "S1", ""), Of(Kind::Navigated, "S1", "A"), Context("S1", true, 1),
        Context("", false, 2), Of(Kind::Swap, "", "A"), Context("", true, 1, Kind::Destroyed),
        Context("", false, 2, Kind::Destroyed)}},
      {"A move is called off",
       {Of(Kind::FrameAttached, "", "A"), Context("", true, 1), Opens("S1", "A"), Closes("S1")}},
      {"A frame comes home",
       {Of(Kind::FrameAttached, "", "A"), Opens("S1", "A"), Of(Kind::Navigated, "S1", "A"),
        Context("S1", true, 1), Of(Kind::Swap, "", "A"), Closes("S1"),
        Of(Kind::FrameAttached, "", "A"), Of(Kind::Navigated, "", "A"), Context("", true, 2)}},
      {"A frame is removed while its session still reports",
       {Of(Kind::FrameAttached, "", "A"), Opens("S1", "A"), Of(Kind::Swap, "", "A"),
        Of(Kind::Remove, "", "A"), Of(Kind::Navigated, "S1", "A"), Context("S1", true, 1),
        Closes("S1")}},
      {"A script looks into a frame before its first document",
       {Of(Kind::FrameAttached, "", "A"), Context("", true, 1), Of(Kind::Navigated, "", "A")}},
      {"A page is left and comes back with a frame that has a process of its own",
       {Of(Kind::FrameAttached, "", "A"), Opens("S1", "A"), Of(Kind::Navigated, "S1", "A"),
        Context("S1", true, 1), Of(Kind::Swap, "", "A"), Closes("S1"), PageNavigates(false),
        Opens("S2", "A"), Of(Kind::Tree, "S2", "A"), Context("S2", true, 1), PageNavigates(true),
        Of(Kind::Tree, "S2", "A")}}};
  std::string text;
  for (const auto& [name, events] : stories) {
    Run run;
    std::vector<std::vector<std::string>> rows{
        {"Report", "Asked through", "Main context", "DOM context"}};
    for (const auto& e : events) {
      run.Take(e);
      Require(run, e);
      const auto is = View::Of(run.engine, "A");
      rows.push_back({e.Text(), is.known ? Name(is.session) : "not known",
                      is.main.empty() ? "" : "`" + is.main + "`",
                      is.dom.empty() ? "" : "`" + is.dom + "`"});
    }
    text += "### " + name + "\n\n" + Table(rows);
  }
  return text;
}

// Together a few seconds. `explore` runs larger ones.
constexpr Size kSizes[] = {{1, 0, 1, true, true},  {1, 0, 1, false, true}, {1, 5, 0, true, true},
                           {1, 5, 0, false, true}, {2, 5, 0, true, true},  {2, 5, 0, false, true},
                           {2, 4, 0, true, false}, {2, 4, 0, false, false}};

// More situations than can all be visited: walked at random, with any number of moves.
constexpr Size kWalked[] = {{2, 0, 2, true, true},  {2, 0, 2, false, true},
                            {2, 0, 2, true, false}, {2, 0, 2, false, false},
                            {2, 0, 3, true, true},  {2, 0, 3, false, false}};
constexpr size_t kWalks = 1500;

std::string Spec(const Evidence& seen, const std::vector<Result>& results,
                 const std::vector<Result>& walked) {
  const auto n = [](auto count) { return std::to_string(count); };
  std::string text = R"(# Frame ownership across DevTools sessions

<!-- Generated by model-checking/frames/frame_ownership_test.cc. Do not edit: run it with --write. -->

An iframe from another site runs in a process of its own and is reported on by a
DevTools child session. While a frame moves, two sessions can speak about it, and
nothing orders what one says against what the other says. The engine decides which
to believe in [`page/frame_ownership.h`](../../native/browser/page/frame_ownership.h).
Every table here is what that class did when the test ran it.

## Rules

1. While a frame's child session is open, that session alone speaks for the frame.
   When it closes, the frame is again the one's whose session opened it.
2. What a session says of a frame's contexts is kept for that session. A frame that
   started to move and did not still has the contexts it had.
3. A new document does not end a context. The first one of a frame takes over the
   window of the empty document before it if both are of one origin, with its
   contexts, and Chromium says nothing of them. Those that do end are reported.
4. A frame belongs to the document it is in, and goes when that document's session
   says the document is replaced, swapped out or closed. Once the frame is removed,
   what its session still reports is about nothing.
5. Chromium does not report the frames of a page again when the page comes back from
   the back/forward cache: it opens new sessions for those in other processes and
   says nothing of the rest. The engine asks every session there for its frame tree.
   Only in such a page can a session bring its own frame into being.
6. When a session's process dies, its contexts go and so do the frames inside its
   document. The session stays open and still speaks for the frame, which has no
   document until it navigates again. Until then a snapshot skips it.

## What each report does

A frame `A` in the page. `page#1` is context 1 of the page's session and `S1#1` is
context 1 of child session S1: the numbers repeat between sessions, so a context
used with the wrong session can be another frame's.

)";
  text += Outcomes() + "## Examples\n\n" + Stories();
  text += R"(## What is checked

After every report, in every order:

- no frame is known that was reported removed, or whose document is gone, until its
  page is restored;
- a frame with an open child session is asked through it, and any other frame
  through the session of the document it is in;
- every context in use was reported by the session it is used with, for that frame,
  and has not been reported gone;
- a context the frame's session has reported, and has not reported gone, is in use.

Once every report has arrived, the engine's frames are exactly the browser's: the
same frames, documents, sessions and contexts, and nothing is still kept.

The test tries each move at each point: a frame is inserted, has a script look into its
empty document, navigates in the window of that document or in a new one, moves to a
process of its own, comes back, starts to leave and does not, is removed, crashes, gets
the engine's DOM world, or has its session answer with its frame tree, and the page
navigates, is kept in the back/forward cache, and is restored. Frames inside a document
that goes are reported or not.

With any number of moves, the engine can have some of the last ones still unheard, in
part or whole, when another starts. Names and numbers do not matter to the class, only
which are the same, so there are only so many different situations, and the test goes
on until it has seen every one. It also makes sure that situations it takes for the
same are: whatever can happen next has to lead to the same ones.

)";
  std::vector<std::vector<std::string>> rows{{"Frames", "Moves", "Orders", "States", "Failures"}};
  for (size_t i = 0; i < results.size(); ++i)
    rows.push_back({kSizes[i].frames == 1 ? "1"
                    : kSizes[i].nested    ? "2, one in the other"
                                          : "2, side by side",
                    kSizes[i].moves ? "up to " + n(kSizes[i].moves)
                                    : "any number, up to " + n(kSizes[i].behind) + " still unheard",
                    kSizes[i].strict ? "as Chromium was seen to send" : "any its channels allow",
                    n(results[i].states), n(results[i].failures.size())});
  text += Table(rows);
  text += "Two frames with any number of moves are more situations than the test can visit each\n"
          "time. It walks through them at random instead, " +
          n(kWalks) +
          " times a size from start to end.\nA walk that chooses evenly among what can happen next "
          "is like every other, so most\nwalks lean their own way: reports of one process arrive "
          "readily and those of another\nlate or last of all, the pages move often or seldom, and "
          "some walks change their minds\non the way.\n\n";
  rows = {{"Frames", "Moves", "Orders", "Steps", "Different states", "Failures"}};
  for (size_t i = 0; i < walked.size(); ++i)
    rows.push_back({kWalked[i].nested ? "2, one in the other" : "2, side by side",
                    "any number, up to " + n(kWalked[i].behind) + " still unheard",
                    kWalked[i].strict ? "as Chromium was seen to send" : "any its channels allow",
                    n(walked[i].steps), n(walked[i].states), n(walked[i].failures.size())});
  text += Table(rows);
  text += R"(To show that it can fail, the test also explores and walks an engine that lets the last
session to report a context have the frame, the cause of iframes lost before 0.1.2, and
requires the failure to be found both ways.

## What Chromium was seen to do

)";
  text +=
      "From " + n(seen.recordings) + " recordings of real pages, " + n(seen.events) +
      " reports, made with\n[`record.py`](record.py). The test replays them through the "
      "class with the same\nchecks, and fails if one breaks an order the first column relies "
      "on.\nAfter " +
      n(seen.compared) +
      " of the reports it also has to have the same frames, sessions and\ncontexts as the engine "
      "that was recorded, so what is tested here is what the engine does.\n\n";
  text += Table({
      {"Relied on", "Seen"},
      {"A frame is reported before a child session opens for it, or its page is being restored",
       n(seen.attached - seen.unknown_attached) + " of " + n(seen.attached) + " sessions"},
      {"A session says nothing after it is reported closed",
       n(seen.after_closed) + " reports after " + n(seen.closed) + " closings"},
      {"A removed frame's id is not used again",
       n(seen.reused) + " of " + n(seen.removed) + " removed"},
      {"\"As seen\" only: a session's navigations and main contexts arrive before its frame moves",
       n(seen.late_commits + seen.late_contexts) + " late in " + n(seen.attached) + " moves"},
      {"\"As seen\" only: the child session closes before the frame is reported back",
       n(seen.early_returns) + " early in " + n(seen.returned + seen.early_returns) + " returns"},
  });
  text += "Also seen, and the reason for the rules:\n\n- " + n(seen.late_dom) +
          " DOM contexts reported by the session a frame had left;\n- " + n(seen.called_off) +
          " child sessions that closed without the frame being swapped out;\n- " +
          n(seen.removed_open) + " frames removed while their session was open;\n- " +
          n(seen.crashed) + " processes that died, each with its session left open;\n- " +
          n(seen.restored) + " pages restored, none with its frames reported again;\n- " +
          n(seen.in_window) +
          " documents that took over the window of the empty one, with its\n"
          "  contexts and no word of them.\n";
  text += R"(
## Not covered

- More frames than the table lists.
- More than one page in the back/forward cache at a time.
- The page itself in another process: its session stays the same, so only its
  contexts change.
- What the engine does around the class, such as completing waiting calls. The
  browser tests cover that.
)";
  return text;
}

std::string Contents(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}
}  // namespace

// frame_ownership_test RECORDINGS SPEC [--write] checks everything; --write updates the spec.
// frame_ownership_test explore FRAMES MOVES [behind] [any] [beside] [check] [progress] tries one
// size and prints what fails; model-checking/README.md says what the words mean.
// ... walk [WALKS] [seed N] [seeds N] [seconds N] [even] walks that size at random instead.
int main(int argc, char** argv) {
  const std::vector<std::string> args(argv + 1, argv + argc);
  if (args.size() >= 3 && args[0] == "explore") {
    const auto given = [&](const char* word) {
      return std::find(args.begin() + 3, args.end(), word) != args.end();
    };
    const int moves = std::stoi(args[2]);
    const Size size{std::stoi(args[1]), given("behind") ? 0 : moves, given("behind") ? moves : 0,
                    !given("any"), !given("beside")};
    if (given("walk")) {
      // A number after a word, or what it is when the word is not there.
      const auto number = [&](const char* word, double otherwise) {
        const auto at = std::find(args.begin() + 3, args.end(), word);
        return at != args.end() && at + 1 != args.end() ? std::stod(at[1]) : otherwise;
      };
      const auto walks = static_cast<size_t>(number("walk", 1e5));
      const auto seed = static_cast<uint64_t>(number("seed", 1));
      const double seconds = number("seconds", 0);
      // A walker a core, each with the next seed.
      std::vector<std::future<Result>> runs;
      const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
      for (unsigned i = 0; i < static_cast<unsigned>(number("seeds", cores)); ++i)
        runs.push_back(std::async(std::launch::async, Wander, size, walks, seed + i,
                                  given("loses"), seconds, given("even")));
      int failed = 0;
      for (size_t i = 0; i < runs.size(); ++i) {
        const auto result = runs[i].get();
        std::printf("seed %llu: %zu walks, %zu steps, %zu different states, %zu kinds of failure\n",
                    static_cast<unsigned long long>(seed + i), result.walks, result.steps,
                    result.states, result.failures.size());
        for (const auto& [shape, text] : result.failures) std::printf("\n%s\n", text.c_str());
        failed += !result.failures.empty();
      }
      return failed ? 1 : 0;
    }
    const auto result = Explore(size, false, given("check"), given("progress"));
    if (result.merged)
      std::printf("%zu merged, %zu wrongly\n", result.merged, result.wrongly_merged);
    std::printf("%zu states, %zu settled, %zu kinds of failure\n", result.states, result.settled,
                result.failures.size());
    for (const auto& [shape, text] : result.failures) std::printf("\n%s", text.c_str());
    return result.failures.empty() ? 0 : 1;
  }
  if (args.size() < 2) {
    std::fprintf(stderr, "usage: %s RECORDINGS SPEC [--write]\n", argv[0]);
    return 2;
  }
  int failed = 0;
  Evidence seen;
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(args[0]))
    if (entry.path().extension() == ".txt") files.push_back(entry.path());
  std::sort(files.begin(), files.end());
  for (const auto& file : files) {
    std::istringstream in(Contents(file));
    std::vector<std::string> lines;
    int recording = 0;
    const auto replay = [&] {
      if (lines.empty()) return;
      ++recording;
      if (const auto why = Replay(lines, seen); !why.empty()) {
        std::printf("%s, recording %d, %s\n", file.filename().c_str(), recording, why.c_str());
        ++failed;
      }
      lines.clear();
    };
    for (std::string line; std::getline(in, line);) line.empty() ? replay() : lines.push_back(line);
    replay();
  }
  if (!seen.recordings) std::printf("No recordings in %s\n", args[0].c_str()), ++failed;
  if (seen.unknown_attached || seen.after_closed || seen.reused || seen.late_commits ||
      seen.late_contexts || seen.early_returns) {
    std::printf("Chromium was recorded in an order the test takes to be impossible\n");
    ++failed;
  }

  if (const auto why = Found(); !why.empty()) std::printf("%s\n", why.c_str()), ++failed;

  std::vector<std::future<Result>> runs;
  for (const auto& size : kSizes)
    runs.push_back(std::async(std::launch::async, Explore, size, false, size.moves == 0, false));
  std::vector<std::future<Result>> walks;
  for (const auto& size : kWalked)
    walks.push_back(std::async(std::launch::async, Wander, size, kWalks, 1, false, 0.0, false));
  if (Explore({1, 3, 0, true, true}, true).failures.empty())
    std::printf("The engine that loses iframes was not found out\n"), ++failed;
  if (Wander(kWalked[0], kWalks, 1, true).failures.empty())
    std::printf("The engine that loses iframes was not found out by walks\n"), ++failed;
  std::vector<Result> results, walked;
  for (auto& run : runs) results.push_back(run.get());
  for (auto& run : walks) walked.push_back(run.get());
  for (const auto* all : {&results, &walked})
    for (const auto& result : *all)
      for (const auto& [shape, text] : result.failures)
        std::printf("%s\n", text.c_str()), ++failed;

  const auto spec = Spec(seen, results, walked);
  if (args.size() > 2 && args[2] == "--write") {
    std::ofstream(args[1], std::ios::binary) << spec;
  } else if (Contents(args[1]) != spec) {
    std::printf("%s is out of date: run this test with --write\n", args[1].c_str());
    ++failed;
  }
  return failed ? 1 : 0;
}
