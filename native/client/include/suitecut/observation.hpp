// SPDX-License-Identifier: MIT
#pragma once
#include "suitecut/json.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace suitecut {
struct ObservationOptions {
  bool interactive_only = false;
  // Each limit is optional: 0 (the default) means no limit.
  std::size_t max_nodes = 0;
  // Aggregate UTF-8 string bytes, including references and ancestor entries.
  std::size_t max_text_bytes = 0;
  std::size_t max_scan_nodes = 0;
};

// Processes the forest returned by Page::observe without further browser calls.
// Returns flat "nodes" with useful states and actionable references, plus an
// "ancestors" table holding each enclosing container once. A node's "index" is
// its position among its siblings and its optional "parent" indexes the table;
// a table entry has the same "index"/"parent" pair, and "role"/"name" when it is
// a named, unprotected container. Following "parent" links yields the structural
// path and the named ancestor context at any depth with output linear in the
// forest. Entries precede the entries and nodes that refer to them. Explicit
// limit flags distinguish an empty page from partial output. Password-marked
// values/text are omitted.
Json compact_observation(const Json& forest, ObservationOptions options = {});

struct OutlineOptions {
  // Controls, headings and their containers only: no images, and no page text except where two or
  // more controls have one role and name. Each of those keeps the text of the smallest part of the
  // page around it that has any and holds no other of them: its row, its list item, its card.
  bool interactive = false;
  // Each link's target as [url=...].
  bool urls = false;
  // Keep only the lines containing this text (ASCII case-insensitive) and the containers around
  // them. Empty keeps every line.
  std::string query;
  // Optional caller limits: 0 (the default) means no limit. A limit that cuts the outline sets
  // "truncated".
  std::size_t max_controls = 0;
  std::size_t max_bytes = 0;
};

// Renders the forest returned by Page::observe as text for a model to read, in page order and
// without further browser calls: one line per control, heading, landmark and piece of text, e.g.
//   - navigation "Repository"
//     - link "Issues (40)" [ref=e35]
//   - textbox "Search" [ref=e12] [placeholder="Find a file"]
// Indentation is containment. Only a control carries a ref, and its states follow in brackets.
// A wrapper that names nothing and holds fewer than two lines is left out and its lines move up, so
// depth reflects the page's meaningful structure rather than its markup. A container's name is
// printed when its author gave one (a landmark, dialog, table or list), never when it is only the
// text inside it (a row or list item); text already said by the control, heading or container it
// sits in is not repeated. A <select> says what is selected and lists its options on one line
// without refs, since it is set by name:
//   - combobox "State" [ref=e8] [selected="Ohio"]
//     - options "Ohio", "Utah"
// Field values are never printed and nothing inside a password field is
// read. Returns {"outline": text, "controlCount", "lineCount", "truncated"}.
Json outline_observation(const Json& forest, const OutlineOptions& options = {});

// What changed between two outlines of the same page, for a model that has already read the
// first: the lines that are new marked "+ ", the lines that are gone marked "- ", and above each
// of them the unchanged lines it sits inside, marked with two spaces, so a change is read in its
// place. Everything else is left out. A ref names the same element in both outlines, so a
// control whose state changed shows as one line gone and one new with the same ref. Returns
// {"outline": text, "added", "removed", "unchanged"}, the last the number of lines that stayed;
// the text is empty when nothing changed.
Json outline_changes(std::string_view before, std::string_view after);

// The place a node holds on a page, for finding it again after the page replaced its element: a
// re-render builds new elements for the same controls. `key` combines the node's role, its name
// (for a nameless one its own text or placeholder) and the roles and names of the author-named
// containers around it; `ordinal` counts the nodes before it that share the key.
struct NodeIdentity {
  std::uint64_t key = 0;
  std::size_t ordinal = 0;
};
// Every node of the forest that has a ref, in page order, with its identity. Two observations of
// a page that says the same thing give each node the same identity, whatever elements carry it.
// Nothing inside a password field is read, and a field's value is not part of its identity.
std::vector<std::pair<std::string, NodeIdentity>> node_identities(const Json& forest);

// Stateless comparison of compact_observation outputs. Reference/box changes
// alone are ignored. Unique semantic identities survive reordering; a unique
// structural slot can identify a renamed control. Duplicate identities are
// conservatively reported as additions/removals with ambiguous=true. Removals
// are suppressed for incomplete observations. Results retain current refs; the
// result's own "ancestors" table holds the chains its reported nodes refer to.
// This is a UI difference, not proof that two same-looking nodes are identical.
// max_changes 0 (the default) reports every change.
Json observation_diff(const Json& previous, const Json& current, std::size_t max_changes = 0);
}  // namespace suitecut
