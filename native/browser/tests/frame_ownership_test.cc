// SPDX-License-Identifier: MIT
#include "page/frame_ownership.h"
#include <algorithm>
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
        return who + ": frameNavigated " + frame;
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
// of. A context leaves that list when it, or the document it is in, is reported gone.
struct Told {
  struct Of {
    std::string frame, session;
    bool main = false;
  };
  std::map<std::string, int> documents;
  std::set<std::string> removed;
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
  const auto remove = [&](const std::string& root) {
    for (const auto& id : engine.Subtree(root)) engine.Removed(id);
  };
  switch (event.kind) {
    case Kind::Attached:
      told.open[event.child] = event.frame;
      engine.SessionOpened(event.child, event.frame, event.session);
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
      engine.Reported(Report::Tree, event.frame, event.parent, event.session);
      break;
    case Kind::Navigated:
      // The document that is gone takes its frames with it.
      if (engine.Reported(Report::Navigated, event.frame, event.parent, event.session))
        told.documents[event.frame] = event.serial;
      told.End(event.frame, event.session);
      for (const auto& child : engine.Children(event.frame, event.session)) remove(child);
      break;
    case Kind::Swap:
      engine.Swapped(event.frame, event.session);
      told.End(event.frame, event.session);
      for (const auto& child : engine.Children(event.frame, event.session)) remove(child);
      break;
    case Kind::Remove:
      told.removed.insert(event.frame);
      remove(event.frame);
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
    std::string host;
    std::string main, dom;
    int main_id = 0, dom_id = 0, committed = 0;  // committed: serial of its last commit's report.
    int document = 0;                            // Serial of the report of the document it has.
    int inserted = 0;                            // Serial of the report that the frame exists.
    int closed = 0;  // Serial of the report that the session of a move called off closed.
  };
  Ownership engine;
  Told told;
  std::vector<Frame> frames;
  std::map<std::string, std::string> parents;          // Every child session and its parent.
  std::deque<Event> browser;                           // Reports of the browser process.
  std::map<std::string, std::deque<Event>> renderers;  // Reports of each session's process.
  std::set<std::string> live{""};                      // Sessions the engine has not seen close.
  std::map<std::string, int> next_context;
  int next_session = 1, serial = 0, actions = 0;
  // An engine with the bug that lost iframes before 0.1.2.
  bool loses_iframes = false;
  bool strict = true;  // Only the orders seen from Chromium; otherwise all its channels allow.

  Frame& At(const std::string& id) {
    return *std::find_if(frames.begin(), frames.end(), [&](const auto& f) { return f.id == id; });
  }
  Event& Say(std::deque<Event>& to, Event event) {
    event.serial = ++serial;
    to.push_back(std::move(event));
    return to.back();
  }
  Event& Say(const std::string& session, Kind kind, const Frame& frame) {
    return Say(renderers[session], {kind, session, frame.id, frame.parent, "", false, 0, "", 0, 0});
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
    frame.alive = frame.crashed = false;
    frame.gone = true;
    frame.host.clear();
    frame.main.clear();
    frame.dom.clear();
    frame.committed = frame.document = frame.inserted = frame.closed = 0;
  }
  bool Local(const Frame& frame) { return frame.host == At(frame.parent).host; }
  void Commit(Frame& frame) {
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
            f.id += "'";
            for (auto& inside : w.frames)
              if (inside.parent == before) inside.parent = f.id;
            f.gone = false;
          }
          f.alive = true;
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
      if (frame.host == parent->host && !frame.crashed)
        add("moves to a process of its own" + how, [reported](World& w, auto& f) {
          w.DropChildren(f, reported);
          const auto from = f.host;
          const auto child = "S" + std::to_string(w.next_session++);
          w.Say(w.browser, {Kind::Attached, from, f.id, "", child, false, 0, "", 0,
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
        const auto child = "S" + std::to_string(w.next_session++);
        w.Say(w.browser, {Kind::Attached, f.host, f.id, "", child, false, 0, "", 0,
                          w.strict ? f.committed : f.inserted});
        w.parents[child] = f.host;
        w.CloseSession(child);
        f.closed = w.serial;
      });
    if (frame.host != parent->host && !frame.crashed)
      for (const bool lost : {true, false})
        add(lost ? "crashes, losing what it had to say" : "crashes", [lost](World& w, auto& f) {
          if (lost) w.renderers[f.host].clear();
          w.DropChildren(f, false);
          w.Say(f.host, Kind::Crashed, f);
          f.crashed = true;
          f.main.clear();
          f.dom.clear();
        });
    if (!frame.main.empty() && frame.dom.empty())
      add("gets the engine's DOM world", [](World& w, auto& f) { w.NewContext(f, false); });
    if (frame.host != parent->host && !frame.crashed)
      add("has its session answer with its frame tree", [](World& w, auto& f) {
        for (const auto& other : w.frames)
          if (other.alive && other.host == f.host) w.Say(f.host, Kind::Tree, other);
      });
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
                       if (event.kind == Kind::Attached) w.live.insert(event.child);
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
                       }});
  return steps;
}

std::string Name(const std::string& session) { return session.empty() ? "the page" : session; }

// Always true, whatever is still on its way.
std::string Broken(const Ownership& engine, const Told& told) {
  for (const auto& [id, frame] : engine.frames()) {
    if (told.removed.contains(id)) return id + " is known although it was reported removed";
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
  if (world.engine.aside()) return "contexts of another session are still kept";
  for (const auto& truth : world.frames) {
    const auto found = world.engine.frames().find(truth.id);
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

std::string Key(const World& w) {
  std::string key;
  const auto put = [&](const std::string& s) {
    key += s;
    key += '|';
  };
  put(std::to_string(w.actions));
  for (const auto& [id, f] : w.engine.frames()) {
    put(id);
    put(f.parent);
    put(f.session);
    put(std::to_string(f.context));
    put(f.context_identity);
    put(std::to_string(f.utility_context));
    put(f.utility_identity);
  }
  put("s");
  for (const auto& [s, f] : w.engine.sessions()) put(s + "=" + f);
  put("h");
  put(w.engine.Describe());
  for (const auto& f : w.frames) {
    const auto known = w.told.documents.find(f.id);
    put(known != w.told.documents.end() && known->second == f.document ? "=" : "!");
  }
  for (const auto& id : w.told.removed) put(id);
  for (const auto& [id, of] : w.told.contexts) put(id);
  for (const auto& [child, id] : w.told.open) put(child);
  put("t");
  for (const auto& f : w.frames) {
    put(f.alive ? f.host : f.gone ? "gone" : "new");
    put(f.main);
    put(f.dom);
    put(f.crashed ? "c" : "");
  }
  put("q");
  const auto queue = [&](const auto& q) {
    for (const auto& e : q) put(e.Text() + (e.needs ? "n" : ""));
    put("/");
  };
  queue(w.browser);
  for (const auto& [s, q] : w.renderers)
    if (!q.empty()) {
      put(s);
      queue(q);
    }
  return key;
}

struct Result {
  size_t states = 0, settled = 0;
  std::map<std::string, std::string> failures;
};
std::string Shape(std::string why) {
  for (auto& c : why)
    if (c >= '0' && c <= '9') c = 'n';
  return why;
}
Result Explore(int frames, int budget, bool strict, bool nested, bool loses_iframes = false) {
  World start;
  start.frames.push_back({"main", "", true, false, false, "", "page#1", "", 1, 0, 0, 0, 0, 0});
  start.next_context[""] = 1;
  start.engine.Reported(Report::Tree, "main", "", "");
  start.engine.ContextCreated({"main", true, 1, "page#1", ""}, "");
  start.told.contexts["page#1"] = {"main", "", true};
  start.strict = strict;
  start.loses_iframes = loses_iframes;
  const char* names[] = {"A", "B"};
  for (int i = 0; i < frames; ++i) {
    World::Frame f;
    f.id = names[i];
    f.parent = i && nested ? names[i - 1] : "main";
    start.frames.push_back(f);
  }
  struct Node {
    uint32_t parent;
    std::string text;
  };
  std::vector<Node> nodes{{0, "start"}};
  std::vector<std::pair<uint32_t, World>> front, next;
  front.emplace_back(0, start);
  std::unordered_set<std::string> seen;
  Result result;
  while (!front.empty()) {
    next.clear();
    for (auto& [at, world] : front) {
      ++result.states;
      auto why = Broken(world.engine, world.told);
      const auto arrivals = Arrivals(world);
      if (why.empty() && arrivals.empty()) {
        ++result.settled;
        why = Unsettled(world);
      }
      if (!why.empty()) {
        std::vector<std::string> path;
        for (uint32_t n = at; n; n = nodes[n].parent) path.push_back(nodes[n].text);
        std::string text;
        for (auto it = path.rbegin(); it != path.rend(); ++it) text += *it + "\n";
        result.failures.try_emplace(Shape(why), text + "=> " + why + "\n");
        continue;
      }
      auto steps = arrivals;
      if (world.actions < budget)
        for (auto& move : Moves(world)) {
          steps.push_back({move.text, [run = move.run](World& w) {
                             ++w.actions;
                             run(w);
                           }});
        }
      for (const auto& step : steps) {
        World after = world;
        step.run(after);
        if (!seen.insert(Key(after)).second) continue;
        nodes.push_back({at, step.text});
        next.emplace_back(static_cast<uint32_t>(nodes.size() - 1), std::move(after));
      }
    }
    front.swap(next);
  }
  return result;
}

// Recordings of real pages (scripts/record-frame-events.py), several to a file.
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
  } else if (kind == "detached") {
    e.kind = Kind::Detached;
    e.child = word();
  } else if (kind == "frame-attached" || kind == "navigated") {
    e.kind = kind == "navigated" ? Kind::Navigated : Kind::FrameAttached;
    e.frame = word();
    e.parent = word();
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
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto e = Parse(lines[i]);
    ++seen.events;
    if (closed.contains(e.session)) ++seen.after_closed;
    const auto child = std::find_if(told.open.begin(), told.open.end(), [&](const auto& row) {
      return row.second == e.frame && parents.at(row.first) == e.session;
    });
    const bool late = !e.frame.empty() && e.kind != Kind::Attached && child != told.open.end();
    if (late && e.kind == Kind::Navigated) ++seen.late_commits;
    if (late && e.kind == Kind::Context) ++(e.main ? seen.late_contexts : seen.late_dom);
    if (late && e.kind == Kind::Swap) ++seen.late_swaps, swapped.insert(child->first);
    if (e.kind == Kind::Attached) {
      ++seen.attached;
      if (!known.contains(e.frame)) ++seen.unknown_attached;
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
    if (e.kind == Kind::Remove) {
      ++seen.removed;
      if (late) ++seen.removed_open;
      removed.insert(e.frame);
      known.erase(e.frame);
    }
    Deliver(engine, told, parents, e);
    if (const auto why = Broken(engine, told); !why.empty())
      return "line " + std::to_string(i + 1) + " (" + lines[i] + "): " + why;
  }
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
  return {Kind::Attached, "", frame, "", child, false, 0, "", 0, 0};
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
        Closes("S1")}}};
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

struct Size {
  int frames, moves;
  bool strict, nested;
};
// Together a few seconds. `explore` runs larger ones.
constexpr Size kSizes[] = {{1, 6, true, true},  {2, 6, true, true},  {2, 5, true, false},
                           {1, 6, false, true}, {2, 5, false, true}, {2, 4, false, false}};

std::string Spec(const Evidence& seen, const std::vector<Result>& results) {
  const auto n = [](auto count) { return std::to_string(count); };
  std::string text = R"(# Frame ownership across DevTools sessions

<!-- Generated by native/browser/tests/frame_ownership_test.cc. Do not edit: run it with --write. -->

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
3. A frame belongs to the document it is in, and goes when that document's session
   says the document is replaced, swapped out or closed. No session brings its own
   frame into being: once the frame is removed, what its session still reports is
   about nothing.
4. When a session's process dies, its contexts go and so do the frames inside its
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

- no frame is known that was reported removed;
- a frame with an open child session is asked through it, and any other frame
  through the session of the document it is in;
- every context in use was reported by the session it is used with, for that frame,
  and has not been reported gone;
- a context the frame's session has reported, and has not reported gone, is in use.

Once every report has arrived, the engine's frames are exactly the browser's: the
same frames, documents, sessions and contexts, and nothing is still kept.

The test tries each move at each point: a frame is inserted, navigates in its
process, moves to a process of its own, comes back, starts to leave and does not, is
removed, crashes, gets the engine's DOM world, or has its session answer with its
frame tree, and the page navigates. Frames inside a document that goes are reported
or not.

)";
  std::vector<std::vector<std::string>> rows{{"Frames", "Moves", "Orders", "States", "Failures"}};
  for (size_t i = 0; i < results.size(); ++i)
    rows.push_back({kSizes[i].frames == 1 ? "1"
                    : kSizes[i].nested    ? "2, one in the other"
                                          : "2, side by side",
                    "up to " + n(kSizes[i].moves),
                    kSizes[i].strict ? "as Chromium was seen to send" : "any its channels allow",
                    n(results[i].states), n(results[i].failures.size())});
  text += Table(rows);
  text += R"(To show that it can fail, the test also explores an engine that lets the last session
to report a context have the frame, the cause of iframes lost before 0.1.2, and
requires the failure to be found.

## What Chromium was seen to do

)";
  text +=
      "From " + n(seen.recordings) + " recordings of real pages, " + n(seen.events) +
      " reports, made with\n`scripts/record-frame-events.py`. The test replays them through the "
      "class with the same\nchecks, and fails if one breaks an order the first column relies "
      "on.\n\n";
  text += Table({
      {"Relied on", "Seen"},
      {"A frame is reported before a child session opens for it",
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
          n(seen.crashed) + " processes that died, each with its session left open.\n";
  text += R"(
## Not covered

- More frames or moves than the table lists.
- The back/forward cache. The engine's own process turns it off; a host that embeds
  the engine may not. A restored document keeps its contexts, which no order here
  tries.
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
// frame_ownership_test explore FRAMES MOVES [any] [beside] tries one size and prints what fails.
int main(int argc, char** argv) {
  const std::vector<std::string> args(argv + 1, argv + argc);
  if (args.size() >= 3 && args[0] == "explore") {
    const auto given = [&](const char* word) {
      return std::find(args.begin() + 3, args.end(), word) != args.end();
    };
    const auto result =
        Explore(std::stoi(args[1]), std::stoi(args[2]), !given("any"), !given("beside"));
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

  std::vector<std::future<Result>> runs;
  for (const auto& size : kSizes)
    runs.push_back(std::async(std::launch::async, Explore, size.frames, size.moves, size.strict,
                              size.nested, false));
  if (Explore(1, 3, true, true, true).failures.empty())
    std::printf("The engine that loses iframes was not found out\n"), ++failed;
  std::vector<Result> results;
  for (auto& run : runs) results.push_back(run.get());
  for (const auto& result : results)
    for (const auto& [shape, text] : result.failures) std::printf("%s\n", text.c_str()), ++failed;

  const auto spec = Spec(seen, results);
  if (args.size() > 2 && args[2] == "--write") {
    std::ofstream(args[1], std::ios::binary) << spec;
  } else if (Contents(args[1]) != spec) {
    std::printf("%s is out of date: run this test with --write\n", args[1].c_str());
    ++failed;
  }
  return failed ? 1 : 0;
}
