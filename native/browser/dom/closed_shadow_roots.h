// SPDX-License-Identifier: MIT
#pragma once
// A closed shadow root cannot be reached from script, in any world, so a
// snapshot or a locator would leave out what a person sees and uses inside
// one. DevTools can reach it. Before each snapshot the engine asks for the
// scope's markup with every shadow root in it, which costs a fraction of the
// snapshot, and counts the closed ones. The snapshot call compares that count
// with the closed roots it already holds in the scope; when they differ, the
// engine reads the scope's whole description once, hands the roots it does
// not hold yet to the snapshot's world, and the snapshot runs again. So a
// closed root is found on the first snapshot after it is attached, whatever
// its host looks like, and a page without one pays for the markup alone.
//
// The roots are kept in the frame's utility world for as long as its document
// lives, under a name drawn at startup. The page's own world does not have that
// name and cannot guess it, so a query that has to run there finds nothing
// under it and a page cannot put anything in its place.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace suitecut {

inline const std::string& ClosedShadowRootsName() {
  static const std::string name = [] {
    std::random_device device;
    std::string out = "__suitecutClosedRoots";
    for (int i = 0; i < 4; ++i) {
      const std::uint32_t word = device();
      for (int shift = 28; shift >= 0; shift -= 4) out += "0123456789abcdef"[(word >> shift) & 15];
    }
    return out;
  }();
  return name;
}

// The map from a host to its closed shadow root in the world this is evaluated
// in; undefined where the engine has put none.
inline std::string ClosedShadowRootsExpression() {
  return "globalThis." + ClosedShadowRootsName() + "?.roots";
}

// Counts the closed shadow roots in a DOM.getOuterHTML reply that was asked to
// include shadow roots. The reply is JSON text: the markup's quotes are
// escaped, and its '<' may be written as <. Text in the page that spells
// the same tag has its '<' written as &lt; and is not counted; a template
// element with that attribute, or the tag inside a script or a comment, is.
inline std::size_t ClosedShadowRootMarkupCount(std::string_view reply) {
  static constexpr std::string_view tag = "template shadowrootmode=\\\"closed\\\"";
  std::size_t count = 0;
  for (auto at = reply.find(tag); at != std::string_view::npos; at = reply.find(tag, at + 1)) {
    if (at >= 1 && reply[at - 1] == '<') {
      ++count;
    } else if (at >= 6) {
      const auto escape = reply.substr(at - 6, 6);
      if (escape == "\\u003C" || escape == "\\u003c") ++count;
    }
  }
  return count;
}

// The backend node ids of the closed shadow roots in a DOM.describeNode reply
// of a whole subtree. The reply is megabytes on a large page and nests as deep
// as the page does, so it is read as text, in one pass and without recursion.
// Roots inside another frame's document or a template's content are left out:
// the snapshot does not go there.
inline std::vector<int> ClosedShadowRootIds(std::string_view reply) {
  struct Object {
    int backend = 0;
    bool closed = false, apart = false;
  };
  std::vector<Object> open;
  std::vector<int> ids;
  std::string_view key;
  bool keyed = false;
  for (std::size_t at = 0; at < reply.size();) {
    const char next = reply[at];
    if (next == '"') {
      const auto begin = ++at;
      while (at < reply.size() && reply[at] != '"') at += reply[at] == '\\' ? 2 : 1;
      const auto text = reply.substr(begin, std::min(at, reply.size()) - begin);
      ++at;
      auto after = at;
      while (after < reply.size() && (reply[after] == ' ' || reply[after] == '\n')) ++after;
      if (after < reply.size() && reply[after] == ':') {
        key = text;
        keyed = true;
        at = after + 1;
        continue;
      }
      if (keyed && key == "shadowRootType" && text == "closed" && !open.empty())
        open.back().closed = true;
      keyed = false;
    } else if (next == '{') {
      Object object;
      object.apart = (!open.empty() && open.back().apart) ||
                     (keyed && (key == "contentDocument" || key == "templateContent"));
      open.push_back(object);
      keyed = false;
      ++at;
    } else if (next == '}') {
      if (!open.empty()) {
        const auto object = open.back();
        open.pop_back();
        if (object.closed && object.backend > 0 && !object.apart) ids.push_back(object.backend);
      }
      keyed = false;
      ++at;
    } else if (next >= '0' && next <= '9') {
      std::int64_t value = 0;
      while (at < reply.size() && reply[at] >= '0' && reply[at] <= '9') {
        if (value < INT32_MAX) value = value * 10 + (reply[at] - '0');
        ++at;
      }
      if (keyed && key == "backendNodeId" && !open.empty() && value <= INT32_MAX)
        open.back().backend = static_cast<int>(value);
      keyed = false;
    } else {
      if (next == ',' || next == '[') keyed = false;
      ++at;
    }
  }
  return ids;
}

}  // namespace suitecut
