// SPDX-License-Identifier: MIT
#include "suitecut/observation.hpp"
#include <algorithm>
#include <deque>
#include <initializer_list>
#include <map>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace suitecut {
namespace {
const Json* field(const Json& node, std::string_view key) {
  if (!node.is_object()) return nullptr;
  const auto found = node.as_object().find(key);
  return found == node.as_object().end() ? nullptr : &found->second;
}
std::string_view text(const Json& node, std::string_view key) {
  const auto value = field(node, key);
  return value && value->is_string() ? value->as_string() : std::string_view{};
}
bool truth(const Json& node, std::string_view key) {
  const auto value = field(node, key);
  return value && value->is_bool() && value->as_bool();
}
bool password(const Json& node) {
  const auto states = field(node, "states");
  return text(node, "type") == "password" || text(node, "inputType") == "password" ||
         text(node, "role") == "password" || truth(node, "password") || truth(node, "protected") ||
         (states && truth(*states, "protected"));
}
std::size_t utf8_prefix(std::string_view value, std::size_t bytes) {
  auto size = std::min(value.size(), bytes);
  if (size < value.size())
    while (size && (static_cast<unsigned char>(value[size]) & 0xc0) == 0x80) --size;
  return size;
}
bool pointer(const Json& node) { return text(node, "cursor") == "pointer"; }
// A control by its role or state, leaving out the pointer cursor.
bool semantic_control(const Json& node) {
  const auto role = text(node, "role");
  for (const auto candidate :
       {"button", "link", "textbox", "searchbox", "combobox", "listbox", "checkbox", "radio",
        "switch", "slider", "spinbutton", "tab", "menuitem", "menuitemcheckbox", "menuitemradio",
        "option", "treeitem", "scrollbar", "password"})
    if (role == candidate) return true;
  return truth(node, "focusable") || truth(node, "editable") || truth(node, "interactive") ||
         truth(node, "clickable") || !text(node, "inputType").empty();
}
// Whether a node belongs in the controls-only view. The cursor is inherited, so an image or wrapper
// inside a clickable control shows a pointer too; clicking it clicks the control, which is listed
// already. The snapshot emits a pointer generic only where the pointer starts, so a generic inside
// one is there for a reason of its own (a handler, a focus stop, an editor) and stays.
bool listed(const Json& node, bool inside_pointer) {
  return semantic_control(node) ||
         (pointer(node) && (!inside_pointer || text(node, "role") == "generic"));
}
// A node whose text is what a person typed or picked, not a caption: fields, pickers, and a generic
// emitted without a pointer, which the snapshot keeps only for an input, a focus stop or an editor.
// The snapshot gives every field and rich-text editor a readOnly flag, so a read-only or disabled
// editor (editable false) still counts.
bool holds_value(const Json& node) {
  if (password(node) || truth(node, "editable") || field(node, "readOnly") ||
      !text(node, "inputType").empty())
    return true;
  const auto role = text(node, "role");
  for (const auto candidate :
       {"textbox", "searchbox", "combobox", "listbox", "spinbutton", "slider"})
    if (role == candidate) return true;
  return role == "generic" && !pointer(node);
}
// A node whose whole subtree is what a person typed: a text field or a rich-text editor, flagged as
// such by the snapshot. Nothing inside one is a caption, so nothing inside one gets a label (a
// mention chip in a draft, say).
bool holds_draft(const Json& node) {
  const auto role = text(node, "role");
  return truth(node, "editable") || field(node, "readOnly") || role == "textbox" ||
         role == "searchbox";
}
// A nameless control's own visible text, so it can be told apart from its neighbours: a few words,
// read from a bounded walk of its subtree that never enters a field's contents.
std::string visible_text(const Json& node) {
  constexpr std::size_t kBytes = 80, kVisits = 64;
  std::string result;
  std::vector<const Json*> pending{&node};
  for (std::size_t visits = 0; !pending.empty() && visits < kVisits && result.size() < kBytes;
       ++visits) {
    const auto current = pending.back();
    pending.pop_back();
    if (current->is_object() && holds_value(*current)) continue;
    auto value = current->is_string()               ? std::string_view(current->as_string())
                 : text(*current, "role") == "text" ? text(*current, "text")
                                                    : std::string_view{};
    while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
    while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
    if (!value.empty()) {
      if (!result.empty()) result += ' ';
      // One byte past the cap shows whether a cut is needed; the rest of a long text is never
      // copied.
      result += value.substr(0, kBytes + 1 - std::min(result.size(), kBytes + 1));
    }
    const auto children = field(*current, "children");
    if (children && children->is_array())
      for (auto at = children->as_array().rbegin(); at != children->as_array().rend(); ++at)
        pending.push_back(&*at);
  }
  if (result.size() > kBytes) result.resize(utf8_prefix(result, kBytes));
  return result;
}
struct Budget {
  std::size_t limit;  // 0: no limit.
  std::size_t used = 0;
  bool limited = false;
  void copy(Json& target, std::string_view key, std::string_view value, bool indivisible = false) {
    const auto remaining = limit - used;
    const auto length = !limit                                    ? value.size()
                        : indivisible && value.size() > remaining ? 0
                                                                  : utf8_prefix(value, remaining);
    if (length < value.size()) limited = true;
    if (length || value.empty()) target[key] = std::string(value.substr(0, length));
    used += length;
  }
};
Json make_node(const Json& source, std::size_t index, bool hidden, bool descendant_hidden,
               Budget& budget) {
  Json result{{"index", index}};
  budget.copy(result, "role", source.is_string() ? "text" : text(source, "role"), true);
  if (!text(source, "ref").empty()) budget.copy(result, "ref", text(source, "ref"), true);
  for (const auto key : {"name", "text", "value", "valueText", "url", "placeholder", "type",
                         "inputType", "cursor"}) {
    if ((hidden && (std::string_view(key) == "value" || std::string_view(key) == "valueText" ||
                    std::string_view(key) == "text")) ||
        descendant_hidden)
      continue;
    const auto value = field(source, key);
    if (value && value->is_string())
      budget.copy(result, key, value->as_string());
    else if (value && (value->is_bool() || value->is_number()))
      result[key] = *value;
  }
  if (source.is_string() && !hidden) budget.copy(result, "text", source.as_string());
  for (const auto key :
       {"checked",  "disabled", "expanded",  "active",    "invalid",     "level",     "pressed",
        "selected", "focused",  "focusable", "editable",  "interactive", "clickable", "required",
        "readonly", "readOnly", "select",    "multiline", "valuemin",    "valuemax",  "valuenow"}) {
    if (hidden && std::string_view(key) == "valuenow") continue;
    auto value = field(source, key);
    if (!value) {
      const auto states = field(source, "states");
      if (states) value = field(*states, key);
    }
    if (value && (value->is_bool() || value->is_number()))
      result[key] = *value;
    else if (value && value->is_string())
      budget.copy(result, key, value->as_string());
  }
  if (hidden) result["protected"] = true;
  const auto box = field(source, "box");
  if (box && box->is_object()) {
    Json bounded_box(Json::object{});
    for (const auto key : {"x", "y", "width", "height"}) {
      const auto value = field(*box, key);
      if (value && value->is_number()) bounded_box[key] = *value;
    }
    if (!bounded_box.as_object().empty()) result["box"] = std::move(bounded_box);
  } else if (box && box->is_array() && box->as_array().size() == 4 &&
             std::all_of(box->as_array().begin(), box->as_array().end(),
                         [](const Json& value) { return value.is_number(); })) {
    result["box"] = *box;
  }
  return result;
}
bool incomplete(const Json& observation) { return truth(observation, "truncated"); }
constexpr auto kNone = static_cast<std::size_t>(-1);
std::size_t reference(const Json& value, std::size_t below, const char* what) {
  if (!value.is_integer() || value.as_int() < 0 ||
      static_cast<std::uint64_t>(value.as_int()) >= below)
    throw std::invalid_argument(what);
  return static_cast<std::size_t>(value.as_int());
}
std::size_t parent(const Json& node) {
  const auto value = field(node, "parent");
  return value ? static_cast<std::size_t>(value->as_int()) : kNone;
}
// Ancestor chains are interned to small ids shared by both observations, so equal chains compare
// equal in O(1) and no per-node copy of a chain is ever built.
struct Chains {
  std::map<std::tuple<std::size_t, std::string, std::string>, std::size_t> contexts;
  std::map<std::pair<std::size_t, std::int64_t>, std::size_t> slots;
  std::size_t context(std::size_t outer, const Json& entry) {
    return contexts
        .emplace(
            std::tuple{outer, std::string(text(entry, "role")), std::string(text(entry, "name"))},
            contexts.size() + 1)
        .first->second;
  }
  std::size_t slot(std::size_t outer, const Json& entry) {
    return slots.emplace(std::pair{outer, entry.at("index").as_int()}, slots.size() + 1)
        .first->second;
  }
};
struct Observed {
  const Json::array* nodes;
  const Json::array* ancestors;
  std::vector<std::size_t> context, slot;  // Per ancestor entry; 0 is the empty chain.
  std::size_t context_of(const Json& node) const {
    const auto at = parent(node);
    return at == kNone ? 0 : context[at];
  }
  std::size_t slot_of(const Json& node) const {
    const auto at = parent(node);
    return at == kNone ? 0 : slot[at];
  }
};
const Json::array kNoAncestors;
Observed checked(const Json& observation, Chains& chains) {
  const auto nodes = field(observation, "nodes");
  if (!nodes || !nodes->is_array())
    throw std::invalid_argument("Expected compact observation nodes");
  const auto ancestors = field(observation, "ancestors");
  if (ancestors && !ancestors->is_array())
    throw std::invalid_argument("Expected compact observation ancestors");
  Observed result{&nodes->as_array(), ancestors ? &ancestors->as_array() : &kNoAncestors, {}, {}};
  const auto& entries = *result.ancestors;
  for (std::size_t at = 0; at < entries.size(); ++at) {
    const auto& entry = entries[at];
    if (!entry.is_object() || !entry.contains("index") || !entry.at("index").is_integer())
      throw std::invalid_argument("Expected compact observation ancestor with index");
    // Entries precede their descendants, so one forward pass resolves every chain.
    const auto outer = entry.contains("parent")
                           ? reference(entry.at("parent"), at,
                                       "Compact observation ancestor parent must precede it")
                           : kNone;
    const auto outer_context = outer == kNone ? 0 : result.context[outer];
    result.context.push_back(entry.contains("role") || entry.contains("name")
                                 ? chains.context(outer_context, entry)
                                 : outer_context);
    result.slot.push_back(chains.slot(outer == kNone ? 0 : result.slot[outer], entry));
  }
  for (const auto& node : *result.nodes) {
    if (!node.is_object() || !node.contains("index") || !node.at("index").is_integer())
      throw std::invalid_argument("Expected compact observation node with index");
    if (node.contains("parent"))
      (void)reference(node.at("parent"), entries.size(),
                      "Compact observation node parent is not an ancestor");
  }
  return result;
}
Json semantic(const Json& node, const Observed& observed) {
  Json result = node;
  for (const auto key : {"ref", "index", "parent", "box"}) result.as_object().erase(key);
  result["context"] = observed.context_of(node);
  return result;
}
std::string identity(const Json& node, const Observed& observed) {
  auto label = text(node, "name");
  // A text node is its text; a nameless control is known by the text it carries, or else by its
  // placeholder.
  if (label.empty()) label = text(node, text(node, "role") == "text" ? "text" : "label");
  if (label.empty()) label = text(node, "placeholder");
  return Json{{"role", std::string(text(node, "role"))},
              {"name", std::string(label)},
              {"context", observed.context_of(node)}}
      .dump();
}
std::string slot(const Json& node, const Observed& observed) {
  return Json{{"role", std::string(text(node, "role"))},
              {"outer", observed.slot_of(node)},
              {"index", node.at("index")}}
      .dump();
}
// Copies the ancestor entries a node refers to into a destination table once, rewriting parent
// indices.
struct Remap {
  const Json::array* source;
  Json::array* target;
  std::vector<std::size_t> moved = std::vector<std::size_t>(source->size(), kNone);
  Json operator()(Json node) {
    const auto first = parent(node);
    if (first == kNone) return node;
    std::vector<std::size_t> chain;
    for (auto at = first; moved[at] == kNone;) {
      chain.push_back(at);
      at = parent((*source)[at]);
      if (at == kNone) break;
    }
    for (auto at = chain.rbegin(); at != chain.rend(); ++at) {
      Json entry = (*source)[*at];
      if (entry.contains("parent")) entry["parent"] = moved[parent(entry)];
      moved[*at] = target->size();
      target->push_back(std::move(entry));
    }
    node["parent"] = moved[first];
    return node;
  }
};
}  // namespace

Json compact_observation(const Json& forest, ObservationOptions options) {
  if (!forest.is_array()) throw std::invalid_argument("Observation must be an array forest");
  struct Frame {
    const Json::array* nodes;
    std::size_t index = 0;
    bool protected_parent = false;
    std::size_t position = 0;  // The container's index among its siblings.
    bool named = false;
    std::size_t entry = kNone;  // Its ancestors-table index, once an emitted descendant needs it.
    bool pointer = false;       // The container shows a pointer cursor.
    bool draft = false;         // The container is, or sits inside, a field or editor.
  };
  std::vector<Frame> frames{{&forest.as_array()}};
  Json::array ancestors, output;
  Budget budget{options.max_text_bytes};
  // Each open container is emitted into the ancestor table at most once, outermost first, so a node
  // refers to its whole chain by one index and the output stays linear in the forest at any depth.
  const auto enclosing = [&]() -> std::size_t {
    auto first = frames.size();
    while (first > 1 && frames[first - 1].entry == kNone) --first;
    for (auto at = first; at < frames.size(); ++at) {
      Json entry{{"index", frames[at].position}};
      if (at > 1) entry["parent"] = frames[at - 1].entry;
      if (frames[at].named) {
        const auto& container = frames[at - 1].nodes->at(frames[at].position);
        budget.copy(entry, "role", text(container, "role"), true);
        budget.copy(entry, "name", text(container, "name"));
      }
      frames[at].entry = ancestors.size();
      ancestors.push_back(std::move(entry));
    }
    return frames.back().entry;
  };
  std::size_t scanned = 0;
  bool node_limit = false, scan_limit = false;
  while (!frames.empty()) {
    auto& frame = frames.back();
    if (frame.index == frame.nodes->size()) {
      frames.pop_back();
      continue;
    }
    if (options.max_scan_nodes && scanned >= options.max_scan_nodes) {
      scan_limit = true;
      break;
    }
    const auto index = frame.index++;
    const auto& node = frame.nodes->at(index);
    ++scanned;
    if (!node.is_object() && !node.is_string()) continue;
    const bool protected_parent = frame.protected_parent;
    const bool hidden = protected_parent || password(node);
    if (!options.interactive_only || listed(node, frame.pointer)) {
      if (options.max_nodes && output.size() >= options.max_nodes) {
        node_limit = true;
        break;
      }
      auto made = make_node(node, index, hidden, protected_parent, budget);
      // Controls are listed without the text around them, so a nameless one carries its own. Whole
      // or not at all: a cut label would name the same control differently from one observation to
      // the next.
      if (options.interactive_only && !hidden && !frame.draft && !made.contains("name") &&
          !holds_value(node) && field(node, "children"))
        if (const auto label = visible_text(node); !label.empty())
          budget.copy(made, "label", label, true);
      if (const auto at = enclosing(); at != kNone) made["parent"] = at;
      output.push_back(std::move(made));
    }
    const auto children = field(node, "children");
    if (!children || !children->is_array() || children->as_array().empty()) continue;
    frames.push_back({&children->as_array(), 0, hidden, index,
                      !hidden && !text(node, "name").empty(), kNone, pointer(node),
                      frame.draft || holds_draft(node)});
  }
  return Json{{"nodes", std::move(output)},
              {"ancestors", std::move(ancestors)},
              {"truncated", node_limit || scan_limit || budget.limited},
              {"nodeLimit", node_limit},
              {"textLimit", budget.limited},
              {"scanLimit", scan_limit},
              {"scannedNodes", scanned},
              {"textBytes", budget.used}};
}

namespace {
bool one_of(std::string_view value, std::initializer_list<std::string_view> candidates) {
  return std::find(candidates.begin(), candidates.end(), value) != candidates.end();
}
// A state from the node or its "states" object.
const Json* state(const Json& node, std::string_view key) {
  if (const auto value = field(node, key)) return value;
  const auto states = field(node, "states");
  return states ? field(*states, key) : nullptr;
}
bool on(const Json& node, std::string_view key) {
  const auto value = state(node, key);
  return value && value->is_bool() && value->as_bool();
}
// Runs of ASCII whitespace become one space and the ends are trimmed, as a page renders them.
std::string squeezed(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  bool gap = false;
  for (const auto c : value) {
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f') {
      gap = !result.empty();
      continue;
    }
    if (gap) result += ' ';
    gap = false;
    result += c;
  }
  return result;
}
// Text worth a line of its own: a letter or digit in any script, not a lone separator such as "|".
bool worded(std::string_view value) {
  return std::any_of(value.begin(), value.end(), [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte >= 0x80 || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') ||
           (byte >= 'A' && byte <= 'Z');
  });
}
// Only the quote, the backslash and control characters are escaped, so other scripts stay as they
// are.
void escape(std::string& line, std::string_view value) {
  constexpr char kHex[] = "0123456789abcdef";
  for (const auto c : value) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      line += '\\';
      line += c;
    } else if (byte < 0x20) {
      line += "\\u00";
      line += kHex[byte >> 4];
      line += kHex[byte & 15];
    } else {
      line += c;
    }
  }
}
void quote(std::string& line, std::string_view value) {
  line += '"';
  escape(line, value);
  line += '"';
}
std::string lowered(std::string_view value) {
  std::string result(value);
  for (auto& c : result)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return result;
}
// A node whose "text" is what a person typed or picked rather than what the page says.
bool field_like(const Json& node) {
  return password(node) || on(node, "editable") || field(node, "readOnly") ||
         !text(node, "inputType").empty() ||
         one_of(text(node, "role"),
                {"textbox", "searchbox", "combobox", "listbox", "spinbutton", "slider"});
}
// Containers that mean something to a reader. Everything else that is neither a control nor text
// (a generic, a paragraph, a cell) is markup: its lines belong to the nearest container above.
bool container(std::string_view role) {
  return one_of(
      role, {"navigation", "main",     "banner",     "contentinfo", "complementary", "search",
             "form",       "region",   "dialog",     "alertdialog", "menu",          "menubar",
             "tablist",    "tabpanel", "toolbar",    "tree",        "grid",          "treegrid",
             "table",      "list",     "listitem",   "row",         "article",       "alert",
             "status",     "group",    "radiogroup", "figure",      "iframe",        "progressbar",
             "meter",      "feed",     "log",        "timer"});
}
// A row's or list item's accessible name is the text inside it, which the outline prints anyway.
bool named_by_content(std::string_view role) { return one_of(role, {"row", "listitem"}); }
// Containers that tell the reader something even with no name and one line inside.
bool landmark(std::string_view role) {
  return one_of(role, {"navigation", "main", "banner", "contentinfo", "complementary", "search",
                       "form", "dialog", "alertdialog", "menu", "menubar", "tablist", "tabpanel",
                       "toolbar", "iframe", "alert", "status"});
}
// Containers that are a statement by themselves once named: a status line, a progress bar, a frame
// whose document could not be read.
bool standalone(std::string_view role) {
  return one_of(role, {"alert", "status", "progressbar", "meter", "timer", "iframe", "log"});
}
void append_states(std::string& line, const Json& node, std::string_view role, bool hidden,
                   const OutlineOptions& options, std::string_view shown) {
  if (const auto checked = state(node, "checked")) {
    if (checked->is_bool() && checked->as_bool()) line += " [checked]";
    if (checked->is_string() && checked->as_string() == "mixed") line += " [checked=mixed]";
  }
  if (on(node, "pressed")) line += " [pressed]";
  if (const auto expanded = state(node, "expanded"); expanded && expanded->is_bool())
    line += expanded->as_bool() ? " [expanded]" : " [expanded=false]";
  for (const auto key : {"selected", "disabled", "required", "focused"})
    if (on(node, key)) (line += " [") += std::string(key) + "]";
  if (on(node, "readOnly") || on(node, "readonly")) line += " [readonly]";
  if (const auto invalid = state(node, "invalid");
      invalid && ((invalid->is_bool() && invalid->as_bool()) ||
                  (invalid->is_string() && invalid->as_string() != "false")))
    line += " [invalid]";
  // What the role says already is not said again: a checkbox is a checkbox input that can be set.
  if (on(node, "editable") &&
      !one_of(role, {"textbox", "searchbox", "combobox", "password", "checkbox", "radio", "switch",
                     "spinbutton", "slider"}))
    line += " [editable]";
  if (hidden) {
    line += " [protected]";
    return;
  }
  const auto implied = [&](std::string_view type) {
    return type == "text" || type == role || (type == "search" && role == "searchbox") ||
           (type == "number" && role == "spinbutton") || (type == "range" && role == "slider") ||
           (type == "checkbox" && role == "switch");
  };
  if (const auto type = text(node, "inputType"); !type.empty() && !implied(type))
    (line += " [type=") += std::string(type) + "]";
  if (const auto placeholder = squeezed(text(node, "placeholder"));
      !placeholder.empty() && placeholder != shown) {
    line += " [placeholder=";
    quote(line, placeholder);
    line += ']';
  }
  if (const auto now = state(node, "valuenow"); now && now->is_number())
    (line += " [value=") += now->dump() + "]";
  if (options.urls)
    if (const auto url = text(node, "url"); !url.empty()) {
      line += " [url=";
      quote(line, url);
      line += ']';
    }
}
}  // namespace

Json outline_observation(const Json& forest, const OutlineOptions& options) {
  if (!forest.is_array()) throw std::invalid_argument("Observation must be an array forest");
  enum class Kind { control, text, container };
  struct Item {
    Kind kind;
    std::string line;
    std::size_t parent;    // The item it sits in, or kNone at the top.
    bool wrapper = false;  // A container that names nothing and is not a landmark.
    bool alone = false;    // A container that stays with one line inside.
    bool empty = false;    // A container that stays with nothing inside.
    bool matched = false;  // Its own line contains the query.
    bool prose = false;    // A line of page text, which the text that follows it joins.
    bool keep = true;
    bool options = false;      // The choices of a <select>, which the next one joins.
    std::size_t node = kNone;  // The page node it was made from, an index into `up`.
    std::size_t lines = 0;     // Kept lines directly inside it.
  };
  struct Frame {
    const Json::array* nodes;
    std::size_t index = 0;
    std::size_t item = kNone;           // What the nodes' lines sit in.
    const std::string* said = nullptr;  // The name of the control, heading or container above.
    bool pointer = false;
    bool draft = false;
    bool block = false;          // Leaving it ends a passage of text.
    std::size_t node = kNone;    // The page node the nodes sit in, an index into `up`.
    std::size_t select = kNone;  // The <select> the nodes sit in, an item.
  };
  // Each page node's parent node, in the order the walk meets them: a parent comes before its
  // children. The outline's own tree leaves out the nodes that print nothing; this one does not.
  std::vector<std::size_t> up;
  std::vector<Item> items;
  // Names are compared by address further down the walk, so they must not move.
  std::deque<std::string> names;
  std::vector<Frame> frames{{&forest.as_array()}};
  // The name of the control printed last, when nothing was printed since: a caption that only
  // repeats it (a radio button's label) is left out.
  const std::string* last_control = nullptr;
  // A query is looked for in what the page says (a role, a name, a placeholder), never in the
  // outline's own notation.
  const auto wanted = lowered(options.query);
  const auto has = [&](std::initializer_list<std::string_view> parts) {
    if (wanted.empty()) return false;
    std::string all;
    for (const auto part : parts) (all += lowered(part)) += ' ';
    return all.find(wanted) != std::string::npos;
  };
  const auto add = [&](Kind kind, std::string line, std::size_t parent, bool matched,
                       std::size_t node) {
    items.push_back({kind, std::move(line), parent});
    items.back().matched = matched;
    items.back().node = node;
    last_control = nullptr;
    return items.size() - 1;
  };
  // Whether text met next continues the passage printed last: nothing but inline markup
  // (emphasis, code) has come between them.
  bool joinable = false;
  // The <select> whose selected options are being listed on its line.
  std::size_t selecting = kNone;
  // Controls only: the text is still collected, and kept further down only where it tells apart
  // controls that read the same.
  const auto say = [&](std::string_view value, const Frame& frame, std::size_t node) {
    auto content = squeezed(value);
    if (content.empty()) return;
    const bool joins =
        joinable && !items.empty() && items.back().prose && items.back().parent == frame.item;
    // A lone separator such as "|" says nothing; punctuation that ends a passage belongs to it.
    if (!worded(content) && !joins) return;
    if (frame.said && frame.said->find(content) != std::string::npos) return;
    if (last_control && *last_control == content) return;
    const bool matched = has({content});
    // A sentence broken up by markup reads as a sentence again.
    if (joins) {
      auto& line = items.back().line;
      line.pop_back();  // The closing quote.
      if (std::string_view(".,;:!?)]}%").find(content.front()) == std::string_view::npos)
        line += ' ';
      escape(line, content);
      line += '"';
      items.back().matched = items.back().matched || matched;
      return;
    }
    std::string line = "text ";
    quote(line, content);
    add(Kind::text, std::move(line), frame.item, matched, node);
    items.back().prose = true;
    joinable = true;
  };
  while (!frames.empty()) {
    auto& top = frames.back();
    if (top.index == top.nodes->size()) {
      if (top.block) joinable = false;
      frames.pop_back();
      continue;
    }
    // A copy: pushing a frame below invalidates the reference.
    const auto frame = top;
    const auto& node = top.nodes->at(top.index++);
    if (node.is_string()) {
      say(node.as_string(), frame, frame.node);
      continue;
    }
    if (!node.is_object() || on(node, "hidden")) continue;
    const auto self = up.size();
    up.push_back(frame.node);
    const auto role = text(node, "role");
    if (role == "text") {
      const auto content = text(node, "text");
      say(content.empty() ? text(node, "name") : content, frame, self);
      continue;
    }
    // Anything but inline markup starts a new passage, and ends one when it closes.
    const bool block = !one_of(role, {"strong", "emphasis", "code", "superscript", "subscript",
                                      "mark", "time", "insertion", "deletion"});
    if (block) joinable = false;
    const bool hidden = password(node);
    const auto children = field(node, "children");
    const bool parent =
        !hidden && children && children->is_array() && !children->as_array().empty();
    auto name = squeezed(text(node, "name"));
    // A node with nothing inside carries what it says as "text"; in a field that is what was typed.
    const auto own = parent || hidden || field_like(node) ? std::string_view{} : text(node, "text");
    Frame inner{parent ? &children->as_array() : nullptr,
                0,
                frame.item,
                frame.said,
                frame.pointer || pointer(node),
                frame.draft || holds_draft(node),
                block,
                self,
                frame.select};
    if (role == "option" && frame.select != kNone) {
      // A <select> is set by what its options say, never by clicking one, so they need no refs and
      // no lines of their own. What is selected is said by the select: choosing another option
      // changes that line and leaves the list as it was read.
      if (name.empty()) name = squeezed(parent ? std::string_view(visible_text(node)) : own);
      if (on(node, "selected")) {
        auto& chosen = items[frame.select].line;
        if (selecting == frame.select)
          chosen.replace(chosen.size() - 1, 1, ", ");  // Over the closing bracket.
        else
          chosen += " [selected=";
        quote(chosen, name);
        chosen += ']';
        selecting = frame.select;
      }
      const bool joins =
          !items.empty() && items.back().options && items.back().parent == frame.item;
      std::string line = joins ? ", " : "options ";
      quote(line, name);
      if (on(node, "disabled")) line += " [disabled]";
      const bool matched = has({role, name});
      if (joins) {
        items.back().line += line;
        items.back().matched = items.back().matched || matched;
      } else {
        add(Kind::text, std::move(line), frame.item, matched, self);
        items.back().options = true;
      }
      continue;
    }
    if (!text(node, "ref").empty() && (hidden || listed(node, frame.pointer))) {
      // A nameless control is known by the text it carries, whole or not at all, and never by what
      // a person typed into it.
      if (name.empty() && !hidden && !frame.draft && !holds_value(node))
        name = squeezed(parent ? std::string_view(visible_text(node)) : own);
      std::string line(role.empty() ? "generic" : role);
      if (!name.empty()) {
        line += ' ';
        quote(line, name);
      }
      (line += " [ref=") += std::string(text(node, "ref")) + "]";
      append_states(line, node, role, hidden, options, name);
      inner.item =
          add(Kind::control, std::move(line), frame.item,
              has({role, name, hidden ? std::string_view{} : text(node, "placeholder")}), self);
      names.push_back(std::move(name));
      last_control = &names.back();
      if (!names.back().empty()) inner.said = &names.back();
      if (on(node, "select")) inner.select = inner.item;
      // What it shows, where its name says something else: the amount in a cell labelled by its
      // row, the count on a bell named "Notifications".
      if (!own.empty() && !frame.draft && !holds_value(node)) say(own, inner, self);
    } else if (role == "heading" && !(name.empty() && squeezed(own).empty())) {
      if (name.empty()) name = squeezed(own);
      std::string line = "heading ";
      quote(line, name);
      if (const auto level = state(node, "level"); level && level->is_number())
        (line += " [level=") += level->dump() + "]";
      inner.item = add(Kind::text, std::move(line), frame.item, has({role, name}), self);
      names.push_back(std::move(name));
      inner.said = &names.back();
    } else if (one_of(role, {"img", "image"})) {
      if (!options.interactive && !name.empty() &&
          !(frame.said && frame.said->find(name) != std::string::npos)) {
        std::string line = "img ";
        quote(line, name);
        add(Kind::text, std::move(line), frame.item, has({name}), self);
      }
      continue;
    } else if (!own.empty()) {
      say(own, frame, self);
    } else if (container(role)) {
      std::string line(role);
      const bool named = !name.empty() && !named_by_content(role) &&
                         !(frame.said && frame.said->find(name) != std::string::npos);
      if (named) {
        line += ' ';
        quote(line, name);
      }
      if (const auto now = state(node, "valuenow"); now && now->is_number())
        (line += " [value=") += now->dump() + "]";
      inner.item =
          add(Kind::container, std::move(line), frame.item, named && has({role, name}), self);
      items.back().wrapper = !named && !landmark(role);
      items.back().alone = named || landmark(role);
      items.back().empty = named && standalone(role);
      if (named) {
        names.push_back(std::move(name));
        inner.said = &names.back();
      }
    } else if (!parent && !name.empty()) {
      // Markup that carries its text as a name with nothing inside, such as a labelled icon.
      say(name, frame, self);
    }
    if (parent) frames.push_back(inner);
  }

  // Controls only: page text goes, except where two or more controls read the same (the same role
  // and name: an "Edit" button in every row, an "Add to cart" on every card). Each of those keeps
  // the text of the smallest part of the page around it that has any, provided that part holds no
  // other control reading the same: the row, the list item, the card. Text that would sit around
  // several of them tells none of them apart and goes.
  if (options.interactive) {
    std::vector<bool> worded_part(up.size(), false), needed(up.size(), false);
    for (const auto& item : items)
      if (item.prose)
        for (auto at = item.node; at != kNone && !worded_part[at]; at = up[at])
          worded_part[at] = true;
    std::unordered_map<std::string_view, std::vector<std::size_t>> alike;
    for (std::size_t at = 0; at < items.size(); ++at)
      if (items[at].kind == Kind::control) {
        const std::string_view line = items[at].line;
        alike[line.substr(0, line.find(" [ref="))].push_back(at);
      }
    // How many of the group being looked at each page node holds, and which group that count is of.
    std::vector<std::size_t> held(up.size(), 0), of(up.size(), kNone);
    std::size_t group = 0;
    for (const auto& [line, members] : alike) {
      if (members.size() < 2) continue;
      ++group;
      for (const auto member : members)
        for (auto at = items[member].node; at != kNone; at = up[at]) {
          if (of[at] != group) {
            of[at] = group;
            held[at] = 0;
          }
          ++held[at];
        }
      for (const auto member : members) {
        auto part = up[items[member].node];
        while (part != kNone && !worded_part[part]) part = up[part];
        if (part != kNone && held[part] == 1) needed[part] = true;
      }
    }
    // A parent comes before its children, so one forward pass spreads each part over what it holds.
    for (std::size_t at = 0; at < up.size(); ++at)
      if (!needed[at] && up[at] != kNone) needed[at] = needed[up[at]];
    for (auto& item : items)
      if (item.prose) item.keep = item.node != kNone && needed[item.node];
  }
  // A query keeps the lines that match and the items around each of them; the wrappers among those
  // are then judged like any others.
  if (!wanted.empty()) {
    for (auto& item : items) item.keep = item.keep && item.matched;
    for (auto at = items.size(); at-- > 0;)
      if (items[at].keep && items[at].parent != kNone) items[items[at].parent].keep = true;
  }
  // Children follow their container, so one backward pass counts what each one holds and drops the
  // wrappers left with too little to say; a dropped wrapper's lines count for the one around it.
  std::size_t top_lines = 0;
  const auto lines_of = [&](std::size_t at) -> std::size_t& {
    return at == kNone ? top_lines : items[at].lines;
  };
  for (auto at = items.size(); at-- > 0;) {
    auto& item = items[at];
    if (!item.keep) continue;
    if (item.kind == Kind::container) {
      item.keep = item.lines >= 2 || (item.lines == 1 && item.alone) ||
                  (item.lines == 0 && (item.empty || item.matched));
      if (!item.keep) {
        lines_of(item.parent) += item.lines;
        continue;
      }
    }
    ++lines_of(item.parent);
  }
  // Forward: each line's depth is that of the nearest kept item around it. A nameless wrapper that
  // is the only thing in its container adds a level and nothing else, so it goes too.
  std::vector<std::size_t> around(items.size(), kNone), depth(items.size(), 0);
  std::string out;
  std::size_t controls = 0, count = 0;
  bool truncated = false;
  for (std::size_t at = 0; at < items.size(); ++at) {
    auto& item = items[at];
    if (item.parent != kNone)
      around[at] = items[item.parent].keep ? item.parent : around[item.parent];
    if (!item.keep) continue;
    if (item.kind == Kind::container && item.wrapper && lines_of(around[at]) == 1) {
      lines_of(around[at]) = item.lines;
      item.keep = false;
      continue;
    }
    depth[at] = around[at] == kNone ? 0 : depth[around[at]] + 1;
    const auto size = depth[at] * 2 + 2 + item.line.size() + (out.empty() ? 0 : 1);
    if ((options.max_controls && item.kind == Kind::control && controls == options.max_controls) ||
        (options.max_bytes && out.size() + size > options.max_bytes)) {
      truncated = true;
      break;
    }
    if (!out.empty()) out += '\n';
    out.append(depth[at] * 2, ' ');
    out += "- ";
    out += item.line;
    controls += item.kind == Kind::control;
    ++count;
  }
  return Json{{"outline", std::move(out)},
              {"controlCount", controls},
              {"lineCount", count},
              {"truncated", truncated}};
}

namespace {
using Lines = std::vector<std::string_view>;
Lines split_lines(std::string_view text) {
  Lines lines;
  while (!text.empty()) {
    const auto end = text.find('\n');
    lines.push_back(text.substr(0, end));
    if (end == std::string_view::npos) break;
    text.remove_prefix(end + 1);
  }
  return lines;
}
struct Edit {
  char kind;  // ' ' kept, '+' new, '-' gone
  std::string_view line;
};
// The edits between two runs of lines, by the classic longest-common-subsequence table. Only
// called on runs small enough for the table.
void table_edits(const Lines& a, std::size_t a0, std::size_t a1, const Lines& b, std::size_t b0,
                 std::size_t b1, std::vector<Edit>& out) {
  const auto n = a1 - a0, m = b1 - b0;
  std::vector<std::uint32_t> table((n + 1) * (m + 1), 0);
  const auto at = [&](std::size_t i, std::size_t j) -> std::uint32_t& {
    return table[i * (m + 1) + j];
  };
  for (auto i = n; i-- > 0;)
    for (auto j = m; j-- > 0;)
      at(i, j) =
          a[a0 + i] == b[b0 + j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
  std::size_t i = 0, j = 0;
  while (i < n && j < m) {
    if (a[a0 + i] == b[b0 + j]) {
      out.push_back({' ', b[b0 + j]});
      ++i;
      ++j;
    } else if (at(i + 1, j) >= at(i, j + 1)) {
      out.push_back({'-', a[a0 + i++]});
    } else {
      out.push_back({'+', b[b0 + j++]});
    }
  }
  while (i < n) out.push_back({'-', a[a0 + i++]});
  while (j < m) out.push_back({'+', b[b0 + j++]});
}
// The edits between two runs of any size. Shared leading and trailing lines are kept; a run too
// large for a table is split at the lines that occur exactly once on each side and in the same
// order (a control's line carries its ref, so most lines do), and what lies between two such
// lines is small.
void run_edits(const Lines& a, std::size_t a0, std::size_t a1, const Lines& b, std::size_t b0,
               std::size_t b1, std::vector<Edit>& out, bool split = true) {
  while (a0 < a1 && b0 < b1 && a[a0] == b[b0]) {
    out.push_back({' ', b[b0]});
    ++a0;
    ++b0;
  }
  std::size_t tail = 0;
  while (a0 < a1 - tail && b0 < b1 - tail && a[a1 - tail - 1] == b[b1 - tail - 1]) ++tail;
  a1 -= tail;
  b1 -= tail;
  constexpr std::size_t kTable = 4u << 20;  // cells
  if (a0 == a1 || b0 == b1 || (a1 - a0 + 1) * (b1 - b0 + 1) <= kTable) {
    table_edits(a, a0, a1, b, b0, b1, out);
  } else if (split) {
    std::map<std::string_view, std::pair<std::size_t, std::size_t>> seen;  // line -> (count, at)
    std::map<std::string_view, std::pair<std::size_t, std::size_t>> other;
    for (auto i = a0; i < a1; ++i) {
      auto& entry = seen[a[i]];
      ++entry.first;
      entry.second = i;
    }
    for (auto j = b0; j < b1; ++j) {
      auto& entry = other[b[j]];
      ++entry.first;
      entry.second = j;
    }
    // Lines unique on both sides, in the order of the second run, then the longest run of them
    // that is also in order in the first.
    std::vector<std::pair<std::size_t, std::size_t>> pairs;  // (at in a, at in b)
    for (auto j = b0; j < b1; ++j)
      if (const auto mine = other.find(b[j]); mine->second.first == 1)
        if (const auto theirs = seen.find(b[j]); theirs != seen.end() && theirs->second.first == 1)
          pairs.emplace_back(theirs->second.second, j);
    std::vector<std::size_t> ends, before(pairs.size(), kNone);  // patience: pile tops, links
    for (std::size_t k = 0; k < pairs.size(); ++k) {
      const auto pile = std::lower_bound(ends.begin(), ends.end(), k, [&](auto top, auto value) {
        return pairs[top].first < pairs[value].first;
      });
      if (pile != ends.begin()) before[k] = *(pile - 1);
      if (pile == ends.end())
        ends.push_back(k);
      else
        *pile = k;
    }
    std::vector<std::size_t> anchors;
    for (auto k = ends.empty() ? kNone : ends.back(); k != kNone; k = before[k])
      anchors.push_back(k);
    auto i = a0, j = b0;
    for (auto anchor = anchors.rbegin(); anchor != anchors.rend(); ++anchor) {
      run_edits(a, i, pairs[*anchor].first, b, j, pairs[*anchor].second, out, false);
      out.push_back({' ', b[pairs[*anchor].second]});
      i = pairs[*anchor].first + 1;
      j = pairs[*anchor].second + 1;
    }
    run_edits(a, i, a1, b, j, b1, out, false);
  } else {
    for (auto i = a0; i < a1; ++i) out.push_back({'-', a[i]});
    for (auto j = b0; j < b1; ++j) out.push_back({'+', b[j]});
  }
  for (auto j = b1; j < b1 + tail; ++j) out.push_back({' ', b[j]});
}
}  // namespace

Json outline_changes(std::string_view before, std::string_view after) {
  const auto old_lines = split_lines(before), new_lines = split_lines(after);
  std::vector<Edit> edits;
  run_edits(old_lines, 0, old_lines.size(), new_lines, 0, new_lines.size(), edits);
  struct Open {
    std::size_t depth;
    std::string_view line;
    bool printed;
  };
  // The kept lines a change sits inside are printed once, just above it.
  std::vector<Open> open;
  std::string out;
  std::size_t added = 0, removed = 0, unchanged = 0;
  const auto print = [&](const char* mark, std::string_view line) {
    if (!out.empty()) out += '\n';
    out += mark;
    out += line;
  };
  for (const auto& edit : edits) {
    const auto indent = edit.line.find_first_not_of(' ');
    const auto depth = (indent == std::string_view::npos ? edit.line.size() : indent) / 2;
    while (!open.empty() && open.back().depth >= depth) open.pop_back();
    if (edit.kind == ' ') {
      ++unchanged;
      open.push_back({depth, edit.line, false});
      continue;
    }
    for (auto& around : open)
      if (!around.printed) {
        print("  ", around.line);
        around.printed = true;
      }
    print(edit.kind == '+' ? "+ " : "- ", edit.line);
    ++(edit.kind == '+' ? added : removed);
    open.push_back({depth, edit.line, true});
  }
  return Json{{"outline", std::move(out)},
              {"added", added},
              {"removed", removed},
              {"unchanged", unchanged}};
}

std::vector<std::pair<std::string, NodeIdentity>> node_identities(const Json& forest) {
  if (!forest.is_array()) throw std::invalid_argument("Observation must be an array forest");
  // FNV-1a over each part and a separator, so ("ab", "c") and ("a", "bc") differ.
  const auto mix = [](std::uint64_t hash, std::string_view part) {
    for (const auto c : part) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return (hash ^ 0x1f) * 1099511628211ull;
  };
  struct Frame {
    const Json::array* nodes;
    std::size_t index = 0;
    std::uint64_t context = 14695981039346656037ull;
  };
  std::vector<Frame> frames{{&forest.as_array()}};
  std::vector<std::pair<std::string, NodeIdentity>> result;
  std::map<std::uint64_t, std::size_t> seen;
  while (!frames.empty()) {
    auto& top = frames.back();
    if (top.index == top.nodes->size()) {
      frames.pop_back();
      continue;
    }
    const auto context = top.context;
    const auto& node = top.nodes->at(top.index++);
    if (!node.is_object()) continue;
    const auto role = text(node, "role");
    const bool hidden = password(node);
    auto name = squeezed(text(node, "name"));
    if (name.empty() && !hidden && !field_like(node)) name = squeezed(text(node, "text"));
    if (name.empty() && !hidden) name = squeezed(text(node, "placeholder"));
    if (const auto ref = text(node, "ref"); !ref.empty()) {
      const auto key = mix(mix(context, role), name);
      result.emplace_back(std::string(ref), NodeIdentity{key, seen[key]++});
    }
    const auto children = field(node, "children");
    if (hidden || !children || !children->is_array() || children->as_array().empty()) continue;
    // Only a name its author gave places what is inside a container; a row's name is its content,
    // which may change (a relative date, a count) while the controls in it stay the same.
    const bool places = container(role) && !named_by_content(role) && !text(node, "name").empty();
    frames.push_back(
        {&children->as_array(), 0, places ? mix(mix(context, role), text(node, "name")) : context});
  }
  return result;
}

bool outline_role(std::string_view word) {
  return container(word) ||
         one_of(word, {"button",    "link",     "textbox",  "searchbox",        "combobox",
                       "listbox",   "checkbox", "radio",    "switch",           "slider",
                       "tab",       "menuitem", "option",   "menuitemcheckbox", "menuitemradio",
                       "treeitem",  "heading",  "password", "spinbutton",       "scrollbar",
                       "generic",   "text",     "cell",     "gridcell",         "columnheader",
                       "rowheader", "img",      "image"});
}
namespace {
constexpr const char* kNameForm =
    "Name a control as the outline prints it: button \"Save\", or button \"Open\" in \"EX-2\"";
// One part of a control's name: a role, a name, or both; a place can be a ref instead.
struct Term {
  std::string role, name, ref;
};
// A control's name as it was written. Words without quotes can be read two ways, and so can each
// place after them, so the readings of a name with places are every choice of one way per place:
// twice as many with each place. They are tried against the page as it is matched and never
// written out.
struct Named {
  std::vector<Term> whole;                // All of it as one control with no place, tried first.
  std::vector<Term> controls;             // The control before the first place.
  std::vector<std::vector<Term>> places;  // The ways to read each place, in the order written.
};
bool short_ref(std::string_view word) {
  return word.size() > 1 && word[0] == 'e' &&
         word.find_first_not_of("0123456789", 1) == std::string_view::npos;
}
std::string_view trimmed(std::string_view value) {
  while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
  while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
  return value;
}
// Takes the quoted text at the start of `rest`; false when it does not start with a quote.
bool take_quoted(std::string_view& rest, std::string& out) {
  if (rest.empty() || (rest[0] != '"' && rest[0] != '\'')) return false;
  const auto mark = rest[0];
  for (std::size_t at = 1; at < rest.size(); ++at) {
    if (rest[at] == '\\' && at + 1 < rest.size()) {
      out += rest[++at];
    } else if (rest[at] == mark) {
      rest = trimmed(rest.substr(at + 1));
      return true;
    } else {
      out += rest[at];
    }
  }
  throw std::invalid_argument(kNameForm);
}
// The ways to read words that carry no quotes: a name, a role and a name, a role.
std::vector<Term> bare(std::string_view words, bool place) {
  words = trimmed(words);
  if (words.empty()) throw std::invalid_argument(kNameForm);
  if (place && short_ref(words)) return {{{}, {}, std::string(words)}};
  std::vector<Term> out{{{}, std::string(words), {}}};
  const auto space = words.find(' ');
  const auto first = words.substr(0, space);
  if (outline_role(first))
    out.push_back({std::string(first),
                   space == std::string_view::npos ? std::string{}
                                                   : std::string(trimmed(words.substr(space))),
                   {}});
  return out;
}
Named readings(std::string_view given) {
  auto rest = trimmed(given);
  // A role is a word before the opening quote; anything else before it is part of a bare name.
  const auto quoted = [](std::string_view words) {
    const auto space = words.find(' ');
    const auto after = space == std::string_view::npos ? words : trimmed(words.substr(space));
    return !words.empty() &&
           (words[0] == '"' || words[0] == '\'' ||
            (space != std::string_view::npos && outline_role(words.substr(0, space)) &&
             (after[0] == '"' || after[0] == '\'')));
  };
  const auto take = [&] {
    Term term;
    if (rest[0] != '"' && rest[0] != '\'') {
      const auto space = rest.find(' ');
      term.role = std::string(rest.substr(0, space));
      rest = trimmed(rest.substr(space));
    }
    take_quoted(rest, term.name);
    if (trimmed(term.name).empty()) throw std::invalid_argument(kNameForm);
    return term;
  };
  Named out;
  if (quoted(rest)) {
    out.controls.push_back(take());
  } else {
    // "Open in EX-2": a name can hold the word itself, so the reading without a place goes first.
    out.whole = bare(rest, false);
    const auto in = rest.find(" in ");
    if (in == std::string_view::npos) return out;
    out.controls = bare(rest.substr(0, in), false);
    rest = rest.substr(in + 1);
  }
  while (!rest.empty()) {
    if (!rest.starts_with("in ")) throw std::invalid_argument(kNameForm);
    rest = trimmed(rest.substr(3));
    if (quoted(rest)) {
      out.places.push_back({take()});
    } else {
      const auto next = rest.find(" in ");
      out.places.push_back(bare(rest.substr(0, next), true));
      rest = next == std::string_view::npos ? std::string_view{} : rest.substr(next + 1);
    }
  }
  return out;
}
// How well a text answers a wanted one: 0 the same, 1 as whole words of it, 2 as a part, 3 not.
int likeness(std::string_view said, std::string_view wanted) {
  if (said == wanted) return 0;
  int best = 3;
  const auto letter = [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte >= 0x80 || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z');
  };
  for (auto at = said.find(wanted); !wanted.empty() && at != std::string_view::npos;
       at = said.find(wanted, at + 1)) {
    const auto end = at + wanted.size();
    const bool whole = (at == 0 || !letter(said[at - 1]) || !letter(wanted.front())) &&
                       (end == said.size() || !letter(said[end]) || !letter(wanted.back()));
    best = std::min(best, whole ? 1 : 2);
  }
  return best;
}
constexpr auto kNowhere = static_cast<std::size_t>(-1);
// A node of the page that says something or holds something, in page order.
struct Part {
  const Json* node;
  std::string role;
  std::string name;  // As the outline prints it.
  std::string said;  // The name or the text, in lower case, for comparing.
  std::size_t up = kNowhere;
  std::size_t end = 0;  // One past the last part inside it.
  int level = 0;        // A heading's.
  bool control = false;
};
std::vector<Part> parts_of(const Json& forest) {
  struct Frame {
    const Json::array* nodes;
    std::size_t index = 0, up = kNowhere;
    bool pointer = false, draft = false, select = false;
  };
  std::vector<Part> parts;
  std::vector<Frame> frames{{&forest.as_array()}};
  while (!frames.empty()) {
    auto& top = frames.back();
    if (top.index == top.nodes->size()) {
      if (top.up != kNowhere) parts[top.up].end = parts.size();
      frames.pop_back();
      continue;
    }
    const auto frame = top;
    const auto& node = top.nodes->at(top.index++);
    if (node.is_string()) {
      Part part{&node, "text", squeezed(node.as_string()), {}, frame.up, parts.size() + 1};
      part.said = lowered(part.name);
      if (!frame.draft) parts.push_back(std::move(part));
      continue;
    }
    if (!node.is_object() || on(node, "hidden")) continue;
    Part part{&node, std::string(text(node, "role")), {}, {}, frame.up, parts.size() + 1};
    if (frame.select && part.role == "option") continue;
    const bool secret = password(node);
    const auto children = field(node, "children");
    const bool parent =
        !secret && children && children->is_array() && !children->as_array().empty();
    part.name = squeezed(text(node, "name"));
    part.control = !text(node, "ref").empty() && (secret || listed(node, frame.pointer));
    if (part.name.empty() && !secret && !frame.draft && !holds_value(node) && !field_like(node))
      part.name = squeezed(!parent        ? text(node, "text")
                           : part.control ? std::string_view(visible_text(node))
                                          : std::string_view{});
    part.said = lowered(part.name);
    // What stands in an editor names no control, but can be clicked to put the caret there.
    if (part.said.empty() && !secret && !part.control && !parent && !field_like(node)) {
      part.name = squeezed(text(node, "text"));
      part.said = lowered(part.name);
    }
    // A field with no name is known by its placeholder, which the outline prints beside it.
    if (part.said.empty() && part.control && !secret)
      part.said = lowered(squeezed(text(node, "placeholder")));
    if (part.role == "heading") {
      const auto level = state(node, "level");
      part.level = level && level->is_number() ? static_cast<int>(level->as_double()) : 2;
      if (part.name.empty()) {
        part.name = squeezed(visible_text(node));
        part.said = lowered(part.name);
      }
    }
    parts.push_back(std::move(part));
    if (parent)
      frames.push_back({&children->as_array(), 0, parts.size() - 1, frame.pointer || pointer(node),
                        frame.draft || holds_draft(node), frame.select || on(node, "select")});
  }
  return parts;
}
// What a reader takes as one thing: what is said anywhere in it is said of all of it.
bool unit(std::string_view role) {
  return one_of(
      role, {"row", "listitem", "article", "treeitem", "figure", "dialog", "alertdialog", "alert"});
}
using Span = std::pair<std::size_t, std::size_t>;
std::size_t above(const std::vector<Part>& parts, std::size_t at,
                  bool (*wanted)(std::string_view)) {
  for (at = parts[at].up; at != kNowhere && !wanted(parts[at].role);) at = parts[at].up;
  return at;
}
// What a heading heads: up to the next one of its level or above in the same container.
Span headed(const std::vector<Part>& parts, std::size_t at) {
  const auto around = above(parts, at, container);
  const auto end = around == kNowhere ? parts.size() : parts[around].end;
  auto next = parts[at].end;
  while (next < end && !(parts[next].role == "heading" && parts[next].level <= parts[at].level))
    ++next;
  return {at, next};
}
// The spans of the page a place means, each with the wider one to try when nothing is found in it.
std::vector<std::vector<Span>> spans_of(const std::vector<Part>& parts, const Term& place) {
  const auto extent = [&](std::size_t at) { return Span{at, parts[at].end}; };
  std::vector<std::vector<Span>> out;
  const auto leaf = [&](std::size_t at) {
    std::vector<Span> spans;
    const auto whole = above(parts, at, unit);
    if (parts[at].role == "heading") {
      spans.push_back(headed(parts, at));
      // The first heading of a container is the heading of all of it.
      if (const auto around = above(parts, at, container);
          around != kNowhere && around != whole && parts[around].role != "main") {
        auto first = around;
        while (parts[first].role != "heading") ++first;
        if (first == at) spans.push_back(extent(around));
      }
    }
    if (whole != kNowhere) spans.push_back(extent(whole));
    // What a control or a cell holds is in it.
    if (spans.empty()) spans.push_back(extent(at));
    out.push_back(std::move(spans));
  };
  if (!place.ref.empty()) {
    for (std::size_t at = 0; at < parts.size(); ++at)
      if (text(*parts[at].node, "ref") == place.ref) {
        if (parts[at].end > at + 1)
          out.push_back({extent(at)});
        else
          leaf(at);
      }
    return out;
  }
  const auto wanted = lowered(squeezed(place.name));
  std::vector<int> like(parts.size(), 3);
  if (!wanted.empty())
    for (std::size_t at = 0; at < parts.size(); ++at) like[at] = likeness(parts[at].said, wanted);
  if (!place.role.empty() && place.role != "heading") {
    // Every container of that role that is named so, or that says so inside.
    std::vector<std::pair<std::size_t, int>> held;
    int best = 3;
    for (std::size_t at = 0; at < parts.size(); ++at) {
      if (parts[at].role != place.role) continue;
      const auto close =
          wanted.empty()
              ? 0
              : *std::min_element(like.begin() + static_cast<std::ptrdiff_t>(at),
                                  like.begin() + static_cast<std::ptrdiff_t>(parts[at].end));
      held.emplace_back(at, close);
      best = std::min(best, close);
    }
    for (const auto& [at, close] : held) {
      if (close != best || best == 3) continue;
      // One that only holds another that qualifies is not the one meant.
      const bool holds =
          !wanted.empty() && like[at] != best &&
          std::any_of(held.begin(), held.end(), [&](const auto& other) {
            return other.second == best && other.first > at && other.first < parts[at].end;
          });
      if (!holds) out.push_back({extent(at)});
    }
    return out;
  }
  int best = 3;
  for (std::size_t at = 0; at < parts.size(); ++at)
    if (place.role.empty() || parts[at].role == "heading") best = std::min(best, like[at]);
  if (best == 3) return out;
  for (std::size_t at = 0; at < parts.size(); ++at) {
    if (like[at] != best || (!place.role.empty() && parts[at].role != "heading")) continue;
    if (container(parts[at].role) && parts[at].end > at + 1)
      out.push_back({extent(at)});
    else
      leaf(at);
  }
  return out;
}
std::string brief(std::string value) {
  if (value.size() <= 80) return value;
  value.resize(utf8_prefix(value, 80));
  return value + "...";
}
std::string titled(const Part& part, std::string_view name) {
  std::string line = part.role.empty() ? "generic" : part.role;
  if (!name.empty()) {
    line += ' ';
    quote(line, name);
  }
  return line;
}
// Whether the texts in an element are, put together, the wanted one: the outline prints them as one
// line, so that line has to name the element.
bool says(const std::vector<Part>& parts, std::size_t at, std::string_view wanted) {
  std::string all;
  for (auto inside = at + 1; inside < parts[at].end; ++inside) {
    const auto& part = parts[inside];
    if (part.said.empty() || part.end > inside + 1) continue;
    if (part.control || part.role == "heading") return false;
    if (!all.empty()) all += ' ';
    all += part.said;
    if (!wanted.starts_with(all)) return false;
  }
  return all == wanted;
}
NamedControls::Match describe(const std::vector<Part>& parts, std::size_t at) {
  const auto& part = parts[at];
  std::string ref(text(*part.node, "ref"));
  auto line = titled(part, part.name) + " [ref=" + ref + "]";
  if (on(*part.node, "disabled")) line += " [disabled]";
  // Where it is, by what tells a reader most: its row or card, the heading over it, the container.
  const auto whole = above(parts, at, unit), around = above(parts, at, container);
  std::string where;
  if (whole != kNowhere) {
    auto name = parts[whole].name;
    for (auto inside = whole + 1; name.empty() && inside < parts[whole].end; ++inside)
      if (parts[inside].role == "heading") name = parts[inside].name;
    if (name.empty()) name = squeezed(visible_text(*parts[whole].node));
    where = titled(parts[whole], brief(std::move(name)));
  } else {
    if (around != kNowhere && !parts[around].name.empty())
      where = titled(parts[around], brief(parts[around].name));
    for (auto before = at; where.empty() && before-- > (around == kNowhere ? 0 : around);)
      if (parts[before].role == "heading") {
        if (const auto span = headed(parts, before); at < span.second)
          where = titled(parts[before], brief(parts[before].name));
      }
    for (auto up = around; where.empty() && up != kNowhere; up = above(parts, up, container))
      if (!parts[up].name.empty()) where = titled(parts[up], brief(parts[up].name));
    // Nothing around it has a name: a menu or the page's head still tells it apart.
    if (where.empty() && around != kNowhere) where = parts[around].role;
  }
  if (!where.empty()) line += " in " + where;
  return {std::move(ref), std::move(line)};
}
}  // namespace
void check_control_name(std::string_view name) { (void)readings(name); }
NamedControls controls_named(const Json& forest, std::string_view given,
                             const std::function<bool(const Json&)>& fits) {
  if (!forest.is_array()) throw std::invalid_argument("Observation must be an array forest");
  const auto name = readings(given);
  const auto parts = parts_of(forest);
  NamedControls out;
  // `plain`: elements that are no controls, as a card that can be dragged or a cell to read.
  const auto closeness = [&](const Term& term, std::size_t at, bool plain) {
    const auto& part = parts[at];
    if (part.control == plain || text(*part.node, "ref").empty()) return 3;
    if (!term.role.empty() && part.role != term.role && !(plain && term.role == "text")) return 3;
    if (term.name.empty()) return 0;
    const auto wanted = lowered(squeezed(term.name));
    const auto close = likeness(part.said, wanted);
    return plain && close && says(parts, at, wanted) ? 0 : close;
  };
  // The elements a control's term can mean, before any place.
  const auto named = [&](const Term& control, bool plain) {
    std::vector<std::size_t> candidates;
    for (std::size_t at = 0; at < parts.size(); ++at)
      if (closeness(control, at, plain) < 3 && (!fits || fits(*parts[at].node)))
        candidates.push_back(at);
    return candidates;
  };
  // What each way of reading each place spans on the page, found once.
  std::vector<std::vector<std::vector<std::vector<Span>>>> spans;
  for (const auto& ways : name.places) {
    spans.emplace_back();
    for (const auto& way : ways) spans.back().push_back(spans_of(parts, way));
  }
  const auto within = [](const std::vector<std::size_t>& candidates,
                         const std::vector<std::vector<Span>>& place) {
    std::set<std::size_t> inside;
    for (const auto& tried : place)
      for (const auto& [begin, end] : tried) {
        bool any = false;
        for (const auto at : candidates)
          if (at >= begin && at < end) {
            inside.insert(at);
            any = true;
          }
        if (any) break;
      }
    return std::vector<std::size_t>(inside.begin(), inside.end());
  };
  // The elements each reading of a control and the places leaves, in the order of the readings
  // (the first place's ways vary slowest). What a reading leaves depends only on what the places
  // before left it, so readings that have come to the same elements go on as one, and one that
  // has none left is dropped: the work follows what is on the page, not the count of readings.
  const auto left = [&](const Term& control, bool plain) {
    std::vector<std::vector<std::size_t>> level{named(control, plain)};
    for (const auto& place : spans) {
      std::vector<std::vector<std::size_t>> next;
      std::set<std::vector<std::size_t>> seen;
      for (const auto& candidates : level)
        for (const auto& way : place) {
          auto inside = within(candidates, way);
          if (!inside.empty() && seen.insert(inside).second) next.push_back(std::move(inside));
        }
      level = std::move(next);
    }
    return level;
  };
  // Of a wrapper and what it wraps (a label and its checkbox), the inner one: it is one thing.
  const auto inner = [&](std::vector<std::size_t> matches) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < matches.size(); ++i)
      if (i + 1 == matches.size() || matches[i + 1] >= parts[matches[i]].end)
        out.push_back(matches[i]);
    return out;
  };
  const auto matching = [&](const Term& control, const std::vector<std::size_t>& candidates,
                            int close, bool plain) {
    std::vector<std::size_t> out;
    for (const auto at : candidates)
      if (closeness(control, at, plain) == close) out.push_back(at);
    return inner(std::move(out));
  };
  // Each reading's control and the elements it leaves, in the order the readings are tried.
  const auto chosen = [&](bool plain) {
    std::vector<std::pair<const Term*, std::vector<std::size_t>>> out;
    for (const auto& control : name.whole) out.emplace_back(&control, named(control, plain));
    for (const auto& control : name.controls)
      for (auto& candidates : left(control, plain))
        out.emplace_back(&control, std::move(candidates));
    return out;
  };
  const auto ways = chosen(false);
  // The whole name before whole words of it, and those before a part of a word.
  for (int close = 0; close < 3; ++close)
    for (const auto& [control, candidates] : ways) {
      for (const auto at : matching(*control, candidates, close, false))
        out.found.push_back(describe(parts, at));
      if (!out.found.empty()) {
        out.exact = close == 0;
        return out;
      }
    }
  const auto called = [&](std::size_t at, int close) {
    for (const auto* controls : {&name.whole, &name.controls})
      for (const auto& control : *controls)
        if (!control.name.empty() && closeness({{}, control.name, {}}, at, false) == close)
          return true;
    return false;
  };
  for (int close = 0; close < 3 && out.elsewhere.empty(); ++close)
    for (std::size_t at = 0; at < parts.size(); ++at)
      if (called(at, close)) out.elsewhere.push_back(describe(parts, at));
  if (!out.elsewhere.empty()) return out;
  // No control is called that: what only says it, by the whole of its text.
  for (const auto& [control, candidates] : chosen(true)) {
    if (control->name.empty()) continue;
    for (const auto at : matching(*control, candidates, 0, true))
      out.found.push_back(describe(parts, at));
    if (out.found.empty()) continue;
    out.exact = out.plain = true;
    break;
  }
  return out;
}

Json observation_diff(const Json& previous, const Json& current, std::size_t max_changes) {
  Chains chains;
  const auto before_seen = checked(previous, chains), after_seen = checked(current, chains);
  const auto& before = *before_seen.nodes;
  const auto& after = *after_seen.nodes;
  using Groups = std::map<std::string, std::vector<std::size_t>>;
  Groups old_ids, new_ids, old_slots, new_slots;
  std::vector<std::string> old_identity, new_identity;
  for (std::size_t i = 0; i < before.size(); ++i) {
    old_identity.push_back(identity(before[i], before_seen));
    old_ids[old_identity.back()].push_back(i);
    old_slots[slot(before[i], before_seen)].push_back(i);
  }
  for (std::size_t i = 0; i < after.size(); ++i) {
    new_identity.push_back(identity(after[i], after_seen));
    new_ids[new_identity.back()].push_back(i);
    new_slots[slot(after[i], after_seen)].push_back(i);
  }
  std::vector<bool> old_used(before.size()), new_used(after.size());
  Json::array added, removed, changed, ancestors;
  // Reported nodes refer into this result's own ancestor table, holding only the chains they use.
  Remap from_before{before_seen.ancestors, &ancestors},
      from_after{after_seen.ancestors, &ancestors};
  std::size_t changes = 0;
  bool limited = false, ambiguous = false;
  auto admit = [&] {
    if (max_changes && changes >= max_changes) {
      limited = true;
      return false;
    }
    ++changes;
    return true;
  };
  auto pair = [&](std::size_t old_index, std::size_t new_index) {
    old_used[old_index] = true;
    new_used[new_index] = true;
    if (semantic(before[old_index], before_seen) != semantic(after[new_index], after_seen) &&
        admit())
      changed.push_back(Json{{"before", from_before(before[old_index])},
                             {"after", from_after(after[new_index])}});
  };
  for (const auto& [key, indices] : old_ids) {
    const auto found = new_ids.find(key);
    if (indices.size() > 1 || (found != new_ids.end() && found->second.size() > 1))
      ambiguous = true;
    if (indices.size() == 1 && found != new_ids.end() && found->second.size() == 1)
      pair(indices.front(), found->second.front());
  }
  for (const auto& [key, indices] : old_slots) {
    const auto found = new_slots.find(key);
    if (indices.size() != 1 || found == new_slots.end() || found->second.size() != 1) continue;
    const auto old_index = indices.front(), new_index = found->second.front();
    if (!old_used[old_index] && !new_used[new_index] &&
        old_ids.at(old_identity[old_index]).size() == 1 &&
        new_ids.at(new_identity[new_index]).size() == 1)
      pair(old_index, new_index);
  }
  const bool complete = !incomplete(previous) && !incomplete(current);
  for (std::size_t i = 0; i < after.size(); ++i)
    if (!new_used[i] && admit()) added.push_back(from_after(after[i]));
  if (complete)
    for (std::size_t i = 0; i < before.size(); ++i)
      if (!old_used[i] && admit()) removed.push_back(from_before(before[i]));
  for (const auto& [key, indices] : new_ids) {
    (void)key;
    if (indices.size() > 1) ambiguous = true;
  }
  return Json{{"added", std::move(added)},     {"removed", std::move(removed)},
              {"changed", std::move(changed)}, {"ancestors", std::move(ancestors)},
              {"ambiguous", ambiguous},        {"complete", complete && !limited},
              {"truncated", limited},          {"removalsSuppressed", !complete}};
}
}  // namespace suitecut
