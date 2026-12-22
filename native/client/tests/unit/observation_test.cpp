// SPDX-License-Identifier: MIT
#include "suitecut/observation.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

using suitecut::compact_observation;
using suitecut::Json;
using suitecut::observation_diff;
namespace {
void check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
template <class F>
void rejects(F work) {
  bool rejected = false;
  try {
    work();
  } catch (const std::exception&) {
    rejected = true;
  }
  check(rejected, "Expected bounded observation input rejection");
}
Json control(const char* name, const char* ref = "s1e0") {
  return Json{{"role", "button"}, {"name", name}, {"ref", ref}};
}
}  // namespace
int main() {
  try {
    const Json forest = Json::array{Json{
        {"role", "region"},
        {"name", "Checkout"},
        {"children", Json::array{"Instructions", control("Pay"),
                                 Json{{"role", "textbox"},
                                      {"name", "Password"},
                                      {"type", "password"},
                                      {"value", "private-password"},
                                      {"text", "private-password"},
                                      {"children", Json::array{"nested-password",
                                                               Json{{"role", "text"},
                                                                    {"name", "nested-password"}}}}},
                                 Json{{"role", "slider"},
                                      {"name", "Quantity"},
                                      {"states", Json{{"disabled", false}, {"valuenow", 3}}}}}}}};
    auto full = compact_observation(forest);
    check(full.at("nodes").as_array().size() == 7, "Flattening lost or duplicated nodes");
    check(!full.at("truncated").as_bool(), "Ordinary forest was truncated");
    check(full.at("nodes").at(2).at("index") == Json(1) &&
              full.at("nodes").at(2).at("parent") == Json(0) &&
              !full.at("nodes").at(0).contains("parent"),
          "Structural position is incorrect");
    check(
        full.at("ancestors").at(0) == Json{{"index", 0}, {"role", "region"}, {"name", "Checkout"}},
        "Named context lost");
    check(full.at("nodes").at(4).at("parent") == Json(1) &&
              full.at("ancestors").at(1) == Json{{"index", 2}, {"parent", 0}},
          "Protected container exposed its context or lost its position");
    check(full.at("ancestors").as_array().size() == 2, "Ancestor entries were repeated");
    check(full.dump().find("private-password") == std::string::npos &&
              full.dump().find("nested-password") == std::string::npos,
          "Password data leaked");
    check(full.at("nodes").at(3).at("name").as_string() == "Password", "Password label lost");
    check(full.at("nodes").at(6).at("valuenow").as_int() == 3, "Nested state was lost");
    suitecut::ObservationOptions options;
    options.interactive_only = true;
    auto controls = compact_observation(forest, options);
    check(controls.at("nodes").as_array().size() == 3, "Interactive filtering incorrect");
    check(controls.at("nodes").at(0).at("ref").as_string() == "s1e0", "Reference lost");
    check(controls.at("ancestors")
                  .at(static_cast<std::size_t>(controls.at("nodes").at(0).at("parent").as_int()))
                  .at("name")
                  .as_string() == "Checkout",
          "Filtering lost context");
    const auto custom = compact_observation(
        Json::array{
            Json{{"role", "generic"},
                 {"ref", "s1e2"},
                 {"name", "Custom handle"},
                 {"cursor", "pointer"},
                 {"box", Json::array{1, 2, 10, 20}}},
            Json{{"role", "generic"}, {"ref", "s1e3"}, {"name", "Inert referenced layout"}}},
        options);
    check(custom.at("nodes").as_array().size() == 1 &&
              custom.at("nodes").at(0).at("box") == Json(Json::array{1, 2, 10, 20}),
          "Custom clickable control lost or inert layout advertised as interactive");
    // The cursor is inherited: icons inside a clickable control are not controls of their own, and
    // a nameless control carries its own text so it can be told apart.
    const auto headers = [](const char* stamp) {
      const auto ref = [stamp](int at) {
        return std::string("s") + stamp + "e" + std::to_string(at);
      };
      return Json::array{
          Json{{"role", "generic"},
               {"ref", ref(0)},
               {"cursor", "pointer"},
               {"children",
                Json::array{Json{{"role", "img"}, {"ref", ref(1)}, {"cursor", "pointer"}},
                            "Elements",
                            Json{{"role", "button"},
                                 {"ref", ref(2)},
                                 {"name", "Expand"},
                                 {"cursor", "pointer"}},
                            Json{{"role", "textbox"},
                                 {"type", "password"},
                                 {"children", Json::array{"secret-in-header"}}}}}},
          Json{{"role", "generic"},
               {"ref", ref(3)},
               {"cursor", "pointer"},
               {"children",
                Json::array{Json{{"role", "img"}, {"ref", ref(4)}, {"cursor", "pointer"}},
                            Json{{"role", "text"}, {"text", " Forms "}}}}},
          Json{{"role", "link"},
               {"ref", ref(5)},
               {"name", "Home"},
               {"cursor", "pointer"},
               {"children",
                Json::array{Json{{"role", "img"}, {"ref", ref(6)}, {"cursor", "pointer"}}}}}};
    };
    auto listed = compact_observation(headers("4"), options);
    const auto& rows = listed.at("nodes").as_array();
    check(rows.size() == 5 && listed.dump().find("\"img\"") == std::string::npos,
          "An icon inside a clickable control was listed as its own control");
    check(rows.at(0).at("label").as_string() == "Elements" &&
              rows.at(1).at("name").as_string() == "Expand" &&
              rows.at(3).at("label").as_string() == "Forms" &&
              rows.at(4).at("name").as_string() == "Home",
          "A nameless control lost its text, or a real control inside one was dropped");
    check(listed.dump().find("secret-in-header") == std::string::npos,
          "A nameless control's text read a password field");
    const auto header_diff = observation_diff(listed, compact_observation(headers("5"), options));
    check(!header_diff.at("ambiguous").as_bool() && header_diff.at("added").as_array().empty() &&
              header_diff.at("removed").as_array().empty() &&
              header_diff.at("changed").as_array().empty(),
          "Nameless controls with new refs were reported as changes");
    // A generic inside a clickable control is there for a handler of its own (the snapshot emits a
    // pointer generic only where the pointer starts), so it stays. Labels never carry what was
    // typed or picked.
    const auto row = compact_observation(
        Json::array{
            Json{{"role", "generic"},
                 {"ref", "s6e0"},
                 {"cursor", "pointer"},
                 {"children", Json::array{"Invoice 12",
                                          Json{{"role", "generic"},
                                               {"ref", "s6e1"},
                                               {"cursor", "pointer"},
                                               {"children", Json::array{"Dismiss"}}},
                                          Json{{"role", "generic"},
                                               {"ref", "s6e2"},
                                               {"children", Json::array{"draft-in-editor"}}},
                                          Json{{"role", "combobox"},
                                               {"ref", "s6e3"},
                                               {"cursor", "pointer"},
                                               {"children", Json::array{"picked-option"}}},
                                          Json{{"role", "generic"},
                                               {"ref", "s6e4"},
                                               {"cursor", "pointer"},
                                               {"editable", true},
                                               {"children", Json::array{"typed-text"}}}}}}},
        options);
    const auto& row_nodes = row.at("nodes").as_array();
    check(row_nodes.size() == 4 && row_nodes.at(1).at("ref").as_string() == "s6e1" &&
              row_nodes.at(1).at("label").as_string() == "Dismiss",
          "A handler-backed control inside a clickable one was dropped");
    check(row_nodes.at(0).at("label").as_string() == "Invoice 12 Dismiss" &&
              !row_nodes.at(2).contains("label") && !row_nodes.at(3).contains("label") &&
              row.dump().find("draft-in-editor") == std::string::npos &&
              row.dump().find("picked-option") == std::string::npos &&
              row.dump().find("typed-text") == std::string::npos,
          "A label carried a field's typed or picked value");
    // A rich-text editor inside a clickable card inherits its pointer, as the snapshot emits it: a
    // nameless generic with the editable and readOnly flags, its draft text in paragraphs below. A
    // read-only one is editable false.
    const auto card = compact_observation(
        Json::array{Json{
            {"role", "generic"},
            {"ref", "s9e0"},
            {"cursor", "pointer"},
            {"children",
             Json::array{
                 "Reply",
                 Json{{"role", "generic"},
                      {"ref", "s9e1"},
                      {"cursor", "pointer"},
                      {"readOnly", false},
                      {"editable", true},
                      {"children", Json::array{Json{{"role", "paragraph"},
                                                    {"children", Json::array{"draft-paragraph"}}},
                                               "draft-tail"}}},
                 Json{{"role", "generic"},
                      {"ref", "s9e2"},
                      {"cursor", "pointer"},
                      {"readOnly", true},
                      {"editable", false},
                      {"children", Json::array{"locked-draft"}}}}}}},
        options);
    const auto& card_nodes = card.at("nodes").as_array();
    check(card_nodes.size() == 3 && card_nodes.at(1).at("ref").as_string() == "s9e1" &&
              card_nodes.at(1).at("editable").as_bool() &&
              card_nodes.at(2).at("ref").as_string() == "s9e2",
          "An editor inside a clickable card was dropped or lost its editable flag");
    check(card_nodes.at(0).at("label").as_string() == "Reply" &&
              !card_nodes.at(1).contains("label") && !card_nodes.at(2).contains("label") &&
              card.dump().find("draft-") == std::string::npos &&
              card.dump().find("locked-draft") == std::string::npos,
          "A label carried an editor's draft text");
    // Nothing inside an editor is a caption: a clickable mention chip in the draft is listed,
    // without the draft as its label. Nameless editors are told apart by their placeholders, so a
    // delta pairs the ones that stayed.
    const auto editors = [&](bool both) {
      Json::array forest{Json{
          {"role", "generic"},
          {"ref", "s10e0"},
          {"readOnly", false},
          {"editable", true},
          {"placeholder", "Reply to Ana"},
          {"children", Json::array{"Hi ", Json{{"role", "generic"},
                                               {"ref", "s10e1"},
                                               {"cursor", "pointer"},
                                               {"children", Json::array{"@Alice-in-draft"}}}}}}};
      if (both)
        forest.push_back(Json{{"role", "generic"},
                              {"ref", "s10e2"},
                              {"readOnly", false},
                              {"editable", true},
                              {"placeholder", "Reply to Bo"},
                              {"children", Json::array{"second-draft"}}});
      return compact_observation(forest, options);
    };
    const auto drafts = editors(true);
    const auto& draft_nodes = drafts.at("nodes").as_array();
    check(draft_nodes.size() == 3 && draft_nodes.at(1).at("ref").as_string() == "s10e1" &&
              !draft_nodes.at(1).contains("label") &&
              drafts.dump().find("in-draft") == std::string::npos &&
              drafts.dump().find("second-draft") == std::string::npos,
          "A control inside an editor got the draft as its label");
    const auto one_left = observation_diff(drafts, editors(false));
    check(!one_left.at("ambiguous").as_bool() && one_left.at("added").as_array().empty() &&
              one_left.at("removed").as_array().size() == 1 &&
              one_left.at("changed").as_array().empty(),
          "Nameless editors with placeholders were not paired across observations");
    options.max_text_bytes = 30;  // Room for the role and ref, not the whole label.
    const auto tight =
        compact_observation(Json::array{Json{{"role", "generic"},
                                             {"ref", "s7e0"},
                                             {"cursor", "pointer"},
                                             {"children", Json::array{"A long caption here"}}}},
                            options);
    check(!tight.at("nodes").at(0).contains("label") && tight.at("textLimit").as_bool(),
          "A label was cut to fit the budget");
    options.max_text_bytes = 0;
    const std::string huge(1 << 20, 'x');
    const auto long_label = compact_observation(Json::array{Json{{"role", "generic"},
                                                                 {"ref", "s8e0"},
                                                                 {"cursor", "pointer"},
                                                                 {"children", Json::array{huge}}}},
                                                options);
    check(long_label.at("nodes").at(0).at("label").as_string().size() == 80,
          "A long caption's label is not capped");

    options.max_nodes = 1;
    auto bounded = compact_observation(forest, options);
    check(bounded.at("nodes").as_array().size() == 1 && bounded.at("nodeLimit").as_bool() &&
              bounded.at("truncated").as_bool(),
          "Node budget is not explicit");
    options = {};
    options.max_scan_nodes = 2;
    bounded = compact_observation(forest, options);
    check(bounded.at("scannedNodes").as_int() == 2 && bounded.at("scanLimit").as_bool(),
          "Scan budget exceeded");
    options = {};
    options.max_text_bytes = 6;  // Four role bytes plus an incomplete three-byte scalar.
    bounded = compact_observation(Json::array{Json{{"role", "text"}, {"text", "€€"}}}, options);
    check(bounded.at("textLimit").as_bool() && bounded.at("textBytes").as_int() == 4,
          "UTF8 byte budget split a scalar");
    (void)Json::parse(bounded.dump());
    options.max_text_bytes = 7;
    bounded = compact_observation(Json::array{Json{{"role", "text"}, {"text", "€€"}}}, options);
    check(bounded.at("nodes").at(0).at("text").as_string() == "€", "UTF8 prefix was not preserved");
    options = {};
    options.max_text_bytes = 8;
    bounded = compact_observation(Json::array{control("Pay")}, options);
    check(!bounded.at("nodes").at(0).contains("ref"), "Partial actionable reference exposed");
    options = {};
    options.max_nodes = 0;  // 0 means no limit.
    check(!compact_observation(Json::array{control("Pay")}, options).at("truncated").as_bool(),
          "Zero node option limited output");
    check(!compact_observation(Json::array{}, options).at("truncated").as_bool(),
          "Empty forest falsely truncated");

    auto previous = compact_observation(Json::array{control("Save"), control("Cancel", "s1e1")});
    auto current =
        compact_observation(Json::array{control("Cancel", "s99e8"), control("Save", "s99e9")});
    auto diff = observation_diff(previous, current);
    check(diff.at("changed").as_array().empty() && diff.at("added").as_array().empty() &&
              diff.at("removed").as_array().empty(),
          "References/reordering caused semantic changes");
    current = compact_observation(Json::array{control("Saved", "s2e0"), control("Cancel", "s2e1")});
    diff = observation_diff(previous, current);
    check(diff.at("changed").as_array().size() == 1 && diff.at("added").as_array().empty() &&
              diff.at("changed").at(0).at("after").at("ref").as_string() == "s2e0",
          "Rename/current ref lost");
    auto before_value = Json{
        {"role", "textbox"}, {"name", "Email"}, {"value", "a@example.org"}, {"disabled", false}};
    auto after_value = before_value;
    after_value["value"] = "b@example.org";
    after_value["disabled"] = true;
    diff = observation_diff(compact_observation(Json::array{before_value}),
                            compact_observation(Json::array{after_value}));
    check(diff.at("changed").as_array().size() == 1, "State/value change not detected");
    diff =
        observation_diff(compact_observation(Json::array{"Instruction one", "Instruction two"}),
                         compact_observation(Json::array{"Instruction one", "Instruction three"}));
    check(!diff.at("ambiguous").as_bool() && diff.at("changed").as_array().size() == 1,
          "Distinct text nodes were treated as duplicate controls");
    auto duplicates = compact_observation(Json::array{control("Same"), control("Same", "s1e1")});
    diff = observation_diff(duplicates, duplicates);
    check(diff.at("ambiguous").as_bool() && diff.at("changed").as_array().empty() &&
              diff.at("added").as_array().size() == 2 && diff.at("removed").as_array().size() == 2,
          "Duplicate controls were paired arbitrarily");
    options = {};
    options.max_nodes = 1;
    diff = observation_diff(
        previous, compact_observation(Json::array{control("Save"), control("Cancel")}, options));
    check(diff.at("removed").as_array().empty() && diff.at("removalsSuppressed").as_bool() &&
              !diff.at("complete").as_bool(),
          "Partial observation caused false removal claims");
    diff = observation_diff(previous, compact_observation(Json::array{}), 1);
    check(diff.at("removed").as_array().size() == 1 && diff.at("truncated").as_bool() &&
              !diff.at("complete").as_bool(),
          "Difference output cap ignored");

    Json deep = Json::array{control("Deep")};
    for (int i = 0; i < 70; ++i)
      deep = Json::array{Json{{"role", "group"}, {"children", std::move(deep)}}};
    const auto deep_observation = compact_observation(deep);
    check(!deep_observation.at("truncated").as_bool() &&
              deep_observation.at("nodes").as_array().size() == 71,
          "Deep forest was cut short");
    {
      // Every node refers to its chain by one index, so output stays linear at any depth (it used
      // to copy every named ancestor into every node: nodes x depth).
      constexpr std::size_t levels = 30000;
      const auto tower = [&](const char* leaf, const char* group) {
        Json level = Json::array{control(leaf)};
        for (std::size_t i = 0; i < levels; ++i) {
          Json::array children{control("Step")};
          Json wrapper{{"role", "group"}, {"name", i + 1 == levels ? group : "Level"}};
          wrapper["children"] =
              std::move(level);  // A braced initializer would copy the subtree each level.
          children.push_back(std::move(wrapper));
          level = Json(std::move(children));
        }
        return level;
      };
      const auto tall = compact_observation(tower("Deepest", "Top"));
      const auto& nodes = tall.at("nodes").as_array();
      check(!tall.at("truncated").as_bool() && nodes.size() == 2 * levels + 1 &&
                tall.at("ancestors").as_array().size() == levels,
            "Deep forest lost nodes or repeated ancestors");
      check(tall.dump().size() < 200 * nodes.size(), "Deep observation output is not linear");
      std::size_t named = 0;
      for (auto at = nodes.back().at("parent");;) {
        const auto& entry = tall.at("ancestors").at(static_cast<std::size_t>(at.as_int()));
        named += entry.at("role") == Json("group");
        if (!entry.contains("parent")) {
          check(entry.at("name") == Json("Top"), "Outermost context lost");
          break;
        }
        at = entry.at("parent");
      }
      check(nodes.back().at("name") == Json("Deepest") && named == levels,
            "Deepest node lost part of its context");
      auto refreshed = tall;
      for (auto& node : refreshed["nodes"].as_array()) node["ref"] = "fresh";
      auto deep_diff = observation_diff(tall, refreshed);
      check(deep_diff.at("changed").as_array().empty() &&
                deep_diff.at("added").as_array().empty() &&
                deep_diff.at("ancestors").as_array().empty(),
            "Deep ref refresh became a change");
      deep_diff = observation_diff(tall, compact_observation(tower("Renamed", "Top")));
      check(deep_diff.at("changed").as_array().size() == 1 &&
                deep_diff.at("ancestors").as_array().size() == 2 * levels &&
                deep_diff.at("changed").at(0).at("after").at("name") == Json("Renamed"),
            "Deep rename lost or carried no context");
      // The same slot under a renamed outer group is a context change, found through the interned
      // chains.
      deep_diff = observation_diff(tall, compact_observation(tower("Deepest", "Moved")));
      // Only the top-level step keeps its context; the renamed group and all it encloses changed.
      check(deep_diff.at("changed").as_array().size() == 2 * levels,
            "Outer context change was not reported for its descendants");
    }
    {
      // A slot keeps its identity only with the same context: a moved control is a change, not a
      // match.
      const auto in = [](const char* group) {
        return compact_observation(Json::array{
            Json{{"role", "group"}, {"name", group}, {"children", Json::array{control("Save")}}}});
      };
      const auto moved = observation_diff(in("Billing"), in("Shipping"));
      check(moved.at("changed").as_array().size() == 2 &&
                moved.at("ancestors").as_array().size() == 2,
            "Context change lost");
      for (const auto& change : moved.at("changed").as_array()) {
        if (!change.at("after").contains("ref")) continue;
        const auto& ancestors = moved.at("ancestors");
        check(ancestors.at(static_cast<std::size_t>(change.at("before").at("parent").as_int()))
                          .at("name") == Json("Billing") &&
                  ancestors.at(static_cast<std::size_t>(change.at("after").at("parent").as_int()))
                          .at("name") == Json("Shipping"),
              "Diff ancestors were not self-contained");
      }
      check(observation_diff(in("Billing"), in("Billing")).at("changed").as_array().empty(),
            "Equal context reported as changed");
      rejects([&] {
        auto broken = in("Billing");
        broken["nodes"].as_array()[1]["parent"] = 7;
        (void)observation_diff(broken, broken);
      });
      rejects([&] {
        auto broken = in("Billing");
        broken["ancestors"].as_array()[0]["parent"] = 0;
        (void)observation_diff(broken, broken);
      });
    }
    Json::array long_text(5000, Json(std::string(512, 'x')));
    bounded = compact_observation(long_text);
    check(!bounded.at("truncated").as_bool() && bounded.at("nodes").as_array().size() == 5000 &&
              bounded.at("textBytes").as_int() > 1024 * 1024,
          "Default observation was limited");
    Json::array wide(100000, control("Repeated"));
    options = {};
    options.interactive_only = true;
    options.max_nodes = 16;
    bounded = compact_observation(wide, options);
    check(bounded.at("scannedNodes").as_int() == 17 && bounded.at("nodes").as_array().size() == 16,
          "Wide input is not scanned lazily");
    rejects([] { (void)compact_observation(Json{{"role", "button"}}); });
    {
      suitecut::ObservationOptions limits;
      limits.max_nodes = 4097;
      limits.max_text_bytes = 1024 * 1024 + 1;
      limits.max_scan_nodes = 65537;
      check(!compact_observation(Json::array{}, limits).at("truncated").as_bool(),
            "Large caller limits were rejected");
    }
    (void)observation_diff(previous, current, 4097);
    rejects([&] { (void)observation_diff(Json::array{}, current); });
    {
      using suitecut::outline_observation;
      const auto link = [](const char* name, const char* ref, Json::array children) {
        return Json{{"role", "link"},      {"name", name},     {"ref", ref},
                    {"cursor", "pointer"}, {"url", "/target"}, {"children", std::move(children)}};
      };
      const Json page = Json::array{Json{
          {"role", "generic"},
          {"ref", "e1"},
          {"children",
           Json::array{
               Json{{"role", "navigation"},
                    {"name", "Repository"},
                    {"ref", "e2"},
                    {"children",
                     Json::array{Json{
                         {"role", "list"},
                         {"ref", "e3"},
                         {"children",
                          Json::array{
                              Json{{"role", "listitem"},
                                   {"name", "Issues (40)"},
                                   {"ref", "e4"},
                                   {"children",
                                    Json::array{
                                        link("Issues (40)", "e5",
                                             Json::array{"Issues", Json{{"role", "img"},
                                                                        {"name", "icon"},
                                                                        {"ref", "e6"},
                                                                        {"cursor", "pointer"}}})}}},
                              Json{{"role", "listitem"},
                                   {"name", "Code"},
                                   {"ref", "e7"},
                                   {"children",
                                    Json::array{link("Code", "e8", Json::array{"Code"})}}}}}}}}},
               Json{{"role", "heading"},
                    {"name", "Files"},
                    {"level", 2},
                    {"ref", "e9"},
                    {"children", Json::array{"Files"}}},
               "|", "  2 commits\n today ",
               Json{{"role", "radio"}, {"name", "Wide"}, {"ref", "e10"}, {"checked", true}}, "Wide",
               Json{{"role", "textbox"},
                    {"name", "Password"},
                    {"type", "password"},
                    {"ref", "e11"},
                    {"value", "private-password"},
                    {"children", Json::array{"nested-password"}}},
               Json{{"role", "textbox"},
                    {"name", "Search"},
                    {"ref", "e12"},
                    {"placeholder", "Find a file"},
                    {"value", "typed-value"}},
               Json{{"role", "button"},
                    {"ref", "e13"},
                    {"states", Json{{"expanded", false}}},
                    {"children", Json::array{"Sav\"e \xe2\x9c\x93"}}},
               Json{{"role", "status"}, {"name", "3 results"}, {"ref", "e14"}}}}}};
      const auto outline = outline_observation(page);
      const std::string expected =
          "- navigation \"Repository\"\n"
          "  - link \"Issues (40)\" [ref=e5]\n"
          "    - img \"icon\"\n"
          "  - link \"Code\" [ref=e8]\n"
          "- heading \"Files\" [level=2]\n"
          "- text \"2 commits today\"\n"
          "- radio \"Wide\" [ref=e10] [checked]\n"
          "- textbox \"Password\" [ref=e11] [protected]\n"
          "- textbox \"Search\" [ref=e12] [placeholder=\"Find a file\"]\n"
          "- button \"Sav\\\"e \xe2\x9c\x93\" [ref=e13] [expanded=false]\n"
          "- status \"3 results\"";
      if (outline.at("outline").as_string() != expected)
        throw std::runtime_error("Outline differs:\n" + outline.at("outline").as_string());
      check(outline.at("controlCount") == Json(6) && outline.at("lineCount") == Json(11) &&
                !outline.at("truncated").as_bool(),
            "Outline counts are wrong");
      check(outline.dump().find("private-password") == std::string::npos &&
                outline.dump().find("nested-password") == std::string::npos &&
                outline.dump().find("typed-value") == std::string::npos,
            "Outline exposed a field's contents");
      const auto grid_cell = [](const char* ref, bool focusable) {
        Json node{{"role", "gridcell"}, {"name", "Q4 Cloud"}, {"text", "$11,000"}, {"ref", ref}};
        if (focusable) node["focusable"] = true;
        return node;
      };
      check(outline_observation(
                Json::array{
                    Json{{"role", "grid"},
                         {"name", "Budget"},
                         {"children", Json::array{grid_cell("e1", true), grid_cell("e2", false)}}}})
                    .at("outline") == Json("- grid \"Budget\"\n"
                                           "  - gridcell \"Q4 Cloud\" [ref=e1]\n"
                                           "    - text \"$11,000\"\n"
                                           "  - text \"$11,000\""),
            "A cell that takes the focus is a control and still shows what is in it");
      suitecut::OutlineOptions lean;
      lean.interactive = true;
      lean.urls = true;
      const auto controls = outline_observation(page, lean).at("outline").as_string();
      check(controls.find("- text ") == std::string::npos &&
                controls.find("- img ") == std::string::npos &&
                controls.find("- heading \"Files\" [level=2]") != std::string::npos &&
                controls.find("- link \"Code\" [ref=e8] [url=\"/target\"]") != std::string::npos,
            "Interactive outline kept text or lost a heading, control or link target");
      // Controls only keeps the text that tells one row's button from the next row's, and drops
      // the text around a control that no other control reads like.
      const auto edit = [](const char* ref) {
        return Json{{"role", "cell"},
                    {"children", Json::array{Json{{"role", "button"},
                                                  {"name", "Edit"},
                                                  {"ref", ref},
                                                  {"children", Json::array{"Edit"}}}}}};
      };
      const auto cell = [](const char* text) {
        return Json{{"role", "cell"}, {"children", Json::array{text}}};
      };
      const Json::array people{
          "Staff",
          Json{{"role", "table"},
               {"name", "People"},
               {"children",
                Json::array{Json{{"role", "row"},
                                 {"name", "Name Email"},
                                 {"children", Json::array{cell("Name"), cell("Email")}}},
                            Json{{"role", "row"},
                                 {"name", "Ada ada@example.com Edit"},
                                 {"children",
                                  Json::array{cell("Ada"), cell("ada@example.com"), edit("e1")}}},
                            Json{{"role", "row"},
                                 {"name", "Grace grace@example.com Edit"},
                                 {"children", Json::array{cell("Grace"), cell("grace@example.com"),
                                                          edit("e2")}}}}}},
          Json{{"role", "list"},
               {"children",
                Json::array{Json{{"role", "listitem"}, {"children", Json::array{"Only words"}}},
                            Json{{"role", "listitem"},
                                 {"children", Json::array{"Buy milk", Json{{"role", "button"},
                                                                           {"name", "Delete"},
                                                                           {"ref", "e3"}}}}}}}}};
      const auto row_lines = outline_observation(people, lean).at("outline").as_string();
      const std::string expected_rows =
          "- table \"People\"\n"
          "  - row\n"
          "    - text \"Ada\"\n"
          "    - text \"ada@example.com\"\n"
          "    - button \"Edit\" [ref=e1]\n"
          "  - row\n"
          "    - text \"Grace\"\n"
          "    - text \"grace@example.com\"\n"
          "    - button \"Edit\" [ref=e2]\n"
          "- button \"Delete\" [ref=e3]";
      if (row_lines != expected_rows)
        throw std::runtime_error("Interactive outline of rows differs:\n" + row_lines);
      lean.query = "grace";
      const auto asked = outline_observation(people, lean).at("outline").as_string();
      if (asked != "- table \"People\"\n  - text \"Grace\"\n  - text \"grace@example.com\"")
        throw std::runtime_error("Interactive outline query lost a row's text:\n" + asked);
      lean.query = "only words";
      check(outline_observation(people, lean).at("outline") == Json(""),
            "Interactive outline query matched text the outline leaves out");
      lean.query.clear();
      // The same holds without a table or a list: cards built from plain elements. Text that sits
      // around several controls reading the same tells none apart and goes, like "Shop" here.
      const auto card = [](const char* name, const char* ref) {
        return Json{
            {"role", "generic"},
            {"children",
             Json::array{Json{{"role", "generic"}, {"children", Json::array{name}}}, "In stock",
                         Json{{"role", "generic"},
                              {"children",
                               Json::array{Json{
                                   {"role", "button"}, {"name", "Add to cart"}, {"ref", ref}}}}}}}};
      };
      const Json::array shop{
          Json{{"role", "main"},
               {"children", Json::array{"Shop", card("Kettle", "e4"), card("Toaster", "e5"),
                                        Json{{"role", "button"}, {"name", "Next"}, {"ref", "e6"}},
                                        Json{{"role", "button"}, {"name", "Next"}, {"ref", "e7"}},
                                        Json{{"role", "link"}, {"name", "Help"}, {"ref", "e8"}}}}}};
      const auto cards = outline_observation(shop, lean).at("outline").as_string();
      const std::string expected_cards =
          "- main\n"
          "  - text \"Kettle\"\n"
          "  - text \"In stock\"\n"
          "  - button \"Add to cart\" [ref=e4]\n"
          "  - text \"Toaster\"\n"
          "  - text \"In stock\"\n"
          "  - button \"Add to cart\" [ref=e5]\n"
          "  - button \"Next\" [ref=e6]\n"
          "  - button \"Next\" [ref=e7]\n"
          "  - link \"Help\" [ref=e8]";
      if (cards != expected_cards)
        throw std::runtime_error("Interactive outline of cards differs:\n" + cards);
      suitecut::OutlineOptions find;
      find.query = "CODE";
      check(outline_observation(page, find).at("outline") ==
                Json("- navigation \"Repository\"\n  - link \"Code\" [ref=e8]"),
            "Outline query lost its match or the container around it");
      // The outline's own words are not page content.
      for (const auto* notation : {"ref=", "level", "expanded"}) {
        find.query = notation;
        check(outline_observation(page, find).at("outline") == Json(""),
              "Outline query matched the outline's notation");
      }
      find.query = "find a";
      check(outline_observation(page, find).at("outline") ==
                Json("- textbox \"Search\" [ref=e12] [placeholder=\"Find a file\"]"),
            "Outline query missed a placeholder");
      find.query = "no such text";
      check(outline_observation(page, find).at("outline") == Json("") &&
                outline_observation(page, find).at("lineCount") == Json(0),
            "Outline query without a match printed something");
      suitecut::OutlineOptions limit;
      limit.max_controls = 2;
      auto cut = outline_observation(page, limit);
      check(cut.at("truncated").as_bool() && cut.at("controlCount") == Json(2) &&
                cut.at("outline").as_string().find("e10") == std::string::npos,
            "Caller's control limit was not applied to the outline");
      limit = {};
      limit.max_bytes = 40;
      cut = outline_observation(page, limit);
      check(cut.at("truncated").as_bool() && cut.at("outline").as_string().size() <= 40 &&
                cut.at("outline") == Json("- navigation \"Repository\""),
            "Caller's byte limit cut a line or was exceeded");
      // A wrapper with one line inside disappears; with two it stays and groups them.
      const Json rows = Json::array{Json{
          {"role", "table"},
          {"ref", "e1"},
          {"children", Json::array{Json{{"role", "row"},
                                        {"name", "Ada 36"},
                                        {"ref", "e2"},
                                        {"children", Json::array{"Ada", control("Edit", "e3")}}},
                                   Json{{"role", "row"},
                                        {"name", "Grace"},
                                        {"ref", "e4"},
                                        {"children", Json::array{"Grace"}}}}}}};
      check(outline_observation(rows).at("outline") ==
                Json("- row\n  - text \"Ada\"\n  - button \"Edit\" [ref=e3]\n- text \"Grace\""),
            "Outline kept an empty wrapper or lost a grouping row");
      // A node with nothing inside says its text itself, and text broken up by markup is one
      // passage; what was typed into a field is not page text.
      const Json prose = Json::array{
          Json{{"role", "heading"}, {"ref", "e1"}, {"level", 1}, {"text", "Example Domain"}},
          Json{{"role", "paragraph"},
               {"ref", "e2"},
               {"children",
                Json::array{"Call", Json{{"role", "code"}, {"ref", "e3"}, {"text", "useState"}},
                            "to add state", "."}}},
          Json{{"role", "paragraph"}, {"ref", "e4"}, {"text", "A second paragraph."}},
          control("Save", "e5"),
          Json{{"role", "paragraph"}, {"ref", "e6"}, {"text", "After the button."}},
          Json{{"role", "textbox"},
               {"name", "Code editor"},
               {"ref", "e7"},
               {"editable", true},
               {"text", "typed-into-editor"}},
          Json{{"role", "button"}, {"ref", "e8"}, {"text", "hide"}}};
      const auto read = outline_observation(prose).at("outline").as_string();
      if (read !=
          "- heading \"Example Domain\" [level=1]\n"
          "- text \"Call useState to add state.\"\n"
          "- text \"A second paragraph.\"\n"
          "- button \"Save\" [ref=e5]\n"
          "- text \"After the button.\"\n"
          "- textbox \"Code editor\" [ref=e7]\n"
          "- button \"hide\" [ref=e8]")
        throw std::runtime_error("Outline prose differs:\n" + read);
      // A node's identity is its place on the page, not the element that carries it.
      const auto listed = [](const char* prefix, const char* row_name, bool another) {
        const auto ref = [&](int n) { return std::string(prefix) + std::to_string(n); };
        Json::array rows{Json{{"role", "row"},
                              {"name", row_name},
                              {"ref", ref(2)},
                              {"children", Json::array{control("Delete", ref(3).c_str()),
                                                       control("Open", ref(4).c_str())}}},
                         Json{{"role", "row"},
                              {"name", "second"},
                              {"ref", ref(5)},
                              {"children", Json::array{control("Delete", ref(6).c_str())}}}};
        if (another) rows.push_back(control("Delete", ref(7).c_str()));
        return Json::array{
            Json{{"role", "table"}, {"name", "Files"}, {"ref", ref(1)}, {"children", rows}},
            Json{{"role", "table"},
                 {"name", "Other"},
                 {"ref", ref(8)},
                 {"children", Json::array{control("Delete", ref(9).c_str())}}}};
      };
      const auto place = [](const std::vector<std::pair<std::string, suitecut::NodeIdentity>>& all,
                            const char* ref) {
        for (const auto& [name, identity] : all)
          if (name == ref) return identity;
        throw std::runtime_error("Identity lacks a ref");
      };
      const auto first = suitecut::node_identities(listed("a", "2 hours ago", false));
      const auto again = suitecut::node_identities(listed("b", "3 hours ago", false));
      check(first.size() == 8 && place(first, "a3").key == place(again, "b3").key &&
                place(first, "a6").key == place(first, "a3").key &&
                place(first, "a3").ordinal == 0 && place(again, "b6").ordinal == 1 &&
                place(first, "a4").key != place(first, "a3").key &&
                place(first, "a9").key != place(first, "a3").key && place(first, "a9").ordinal == 0,
            "A node's identity depends on its element, ignores its container, or follows a "
            "row's changing text");
      check(place(suitecut::node_identities(listed("c", "now", true)), "c7").ordinal == 2,
            "Lookalikes are not counted in page order");
      const auto secret = suitecut::node_identities(
          Json::array{Json{{"role", "textbox"},
                           {"name", "Password"},
                           {"type", "password"},
                           {"ref", "p1"},
                           {"children", Json::array{Json{{"role", "generic"}, {"ref", "p2"}}}}}});
      check(secret.size() == 1 && secret[0].first == "p1",
            "A password field's contents were given identities");
      rejects([] { (void)suitecut::node_identities(Json{{"role", "button"}}); });
      // Only what changed between two outlines, each change under the lines it sits inside.
      {
        using suitecut::outline_changes;
        const std::string was =
            "- banner\n"
            "  - button \"Menu\" [ref=e1] [expanded=false]\n"
            "  - link \"Home\" [ref=e2]\n"
            "- main\n"
            "  - heading \"Files\" [level=2]\n"
            "  - list\n"
            "    - link \"a.txt\" [ref=e3]\n"
            "    - link \"b.txt\" [ref=e4]\n"
            "- contentinfo\n"
            "  - link \"Terms\" [ref=e5]";
        const std::string now =
            "- banner\n"
            "  - button \"Menu\" [ref=e1] [expanded]\n"
            "  - menu\n"
            "    - menuitem \"Settings\" [ref=e6]\n"
            "  - link \"Home\" [ref=e2]\n"
            "- main\n"
            "  - heading \"Files\" [level=2]\n"
            "  - list\n"
            "    - link \"a.txt\" [ref=e3]\n"
            "- contentinfo\n"
            "  - link \"Terms\" [ref=e5]";
        const auto changed = outline_changes(was, now);
        const std::string expected =
            "  - banner\n"
            "-   - button \"Menu\" [ref=e1] [expanded=false]\n"
            "+   - button \"Menu\" [ref=e1] [expanded]\n"
            "+   - menu\n"
            "+     - menuitem \"Settings\" [ref=e6]\n"
            "  - main\n"
            "    - list\n"
            "-     - link \"b.txt\" [ref=e4]";
        if (changed.at("outline").as_string() != expected)
          throw std::runtime_error("Outline changes differ:\n" + changed.at("outline").as_string());
        check(changed.at("added") == Json(3) && changed.at("removed") == Json(2) &&
                  changed.at("unchanged") == Json(8),
              "Outline changes are miscounted");
        const auto same = outline_changes(now, now);
        check(same.at("outline") == Json("") && same.at("added") == Json(0) &&
                  same.at("removed") == Json(0),
              "Identical outlines reported a change");
        check(outline_changes("", now).at("added") == Json(11) &&
                  outline_changes(now, "").at("removed") == Json(11),
              "An empty outline is not all new or all gone");
        // Too many lines for one table: split at the lines that occur once on each side.
        std::string large, edited;
        for (int i = 0; i < 6000; ++i) {
          const auto line =
              "- link \"item " + std::to_string(i) + "\" [ref=e" + std::to_string(i) + "]\n";
          large += line;
          if (i != 10 && i != 5000) edited += line;
          if (i == 3000) edited += "- text \"inserted\"\n";
        }
        const auto wide = outline_changes(large, edited);
        check(wide.at("added") == Json(1) && wide.at("removed") == Json(2) &&
                  wide.at("outline") == Json("- - link \"item 10\" [ref=e10]\n"
                                             "+ - text \"inserted\"\n"
                                             "- - link \"item 5000\" [ref=e5000]"),
              "A large outline's changes were not found exactly");
      }
      // A <select> says what is chosen and lists its options on one line without refs, so another
      // choice changes one line. A list box a page built itself keeps an option's ref: it is
      // clicked.
      {
        const auto option = [](const char* name, const char* ref, bool selected = false,
                               bool disabled = false) {
          Json node{{"role", "option"}, {"name", name}, {"ref", ref}};
          if (selected) node["selected"] = true;
          if (disabled) node["disabled"] = true;
          return node;
        };
        const auto states = [&](bool first) {
          return Json::array{
              Json{{"role", "combobox"},
                   {"name", "State"},
                   {"ref", "a"},
                   {"select", true},
                   {"children",
                    Json::array{
                        option("Ohio", "b", first), option("Utah", "c", !first),
                        Json{{"role", "group"},
                             {"name", "Closed"},
                             {"children", Json::array{option("Guam \"GU\"", "d", false, true),
                                                      option("Palau", "e")}}}}}},
              Json{{"role", "listbox"},
                   {"name", "Tags"},
                   {"ref", "f"},
                   {"multiple", true},
                   {"select", true},
                   {"children", Json::array{option("Red", "g", true), option("Blue", "h", true)}}},
              Json{{"role", "listbox"},
                   {"name", "Built"},
                   {"ref", "i"},
                   {"children", Json::array{option("One", "j", true), option("Two", "k")}}}};
        };
        const auto shown = outline_observation(states(true)).at("outline").as_string();
        const std::string wanted =
            "- combobox \"State\" [ref=a] [selected=\"Ohio\"]\n"
            "  - options \"Ohio\", \"Utah\"\n"
            "  - group \"Closed\"\n"
            "    - options \"Guam \\\"GU\\\"\" [disabled], \"Palau\"\n"
            "- listbox \"Tags\" [ref=f] [selected=\"Red\", \"Blue\"]\n"
            "  - options \"Red\", \"Blue\"\n"
            "- listbox \"Built\" [ref=i]\n"
            "  - option \"One\" [ref=j] [selected]\n"
            "  - option \"Two\" [ref=k]";
        if (shown != wanted) throw std::runtime_error("A select's outline differs:\n" + shown);
        const auto other = outline_observation(states(false)).at("outline").as_string();
        const auto chosen = suitecut::outline_changes(shown, other);
        check(chosen.at("outline") == Json("- - combobox \"State\" [ref=a] [selected=\"Ohio\"]\n"
                                           "+ - combobox \"State\" [ref=a] [selected=\"Utah\"]"),
              "Another choice in a select changed more than its own line");
        suitecut::OutlineOptions find;
        find.query = "palau";
        check(outline_observation(states(true), find).at("outline").as_string().find("Palau") !=
                  std::string::npos,
              "A search does not reach the options of a select");
      }
      // An input's type and that it can be set are said only when its role does not say so.
      {
        const auto input = [](const char* role, const char* type) {
          return Json{
              {"role", role}, {"name", "x"}, {"ref", "a"}, {"editable", true}, {"inputType", type}};
        };
        for (const auto& [role, type] :
             std::initializer_list<std::pair<const char*, const char*>>{{"checkbox", "checkbox"},
                                                                        {"switch", "checkbox"},
                                                                        {"radio", "radio"},
                                                                        {"searchbox", "search"},
                                                                        {"spinbutton", "number"},
                                                                        {"slider", "range"},
                                                                        {"textbox", "text"}})
          check(outline_observation(Json::array{input(role, type)}).at("outline") ==
                    Json("- " + std::string(role) + " \"x\" [ref=a]"),
                "The outline repeats what a role says");
        check(outline_observation(Json::array{input("textbox", "email")}).at("outline") ==
                  Json("- textbox \"x\" [ref=a] [type=email]"),
              "The outline lost an input's type");
      }
      Json::array many(50000, control("Repeated"));
      check(outline_observation(many).at("controlCount") == Json(50000),
            "Default outline was limited");
      rejects([] { (void)outline_observation(Json{{"role", "button"}}); });
    }
    {
      // Which control a name points at. `where` is the refs it leaves.
      const auto text = [](const char* say) { return Json{{"role", "text"}, {"text", say}}; };
      const auto heading = [](const char* name, int level) {
        return Json{{"role", "heading"}, {"name", name}, {"level", level}};
      };
      const auto holder = [](const char* role, const char* name, Json::array children) {
        Json node{{"role", role}, {"children", std::move(children)}};
        if (*name) node["name"] = name;
        return node;
      };
      const Json page = Json::array{holder(
          "main", "",
          Json::array{
              heading("Bills", 2), control("Pay", "a"), heading("Due", 3), control("Pay", "b"),
              heading("Refunds", 2), control("Pay", "c"),
              holder("list", "",
                     Json::array{
                         holder("listitem", "", Json::array{text("EX-2"), control("Open", "d")}),
                         holder("listitem", "", Json::array{text("EX-21"), control("Open", "e")})}),
              holder("dialog", "Leave?", Json::array{text("Sure?"), control("Leave", "f")}),
              control("Sign in Google", "g"), control("Save as draft", "h"), control("Save", "i"),
              Json{{"role", "textbox"}, {"ref", "j"}, {"placeholder", "Find"}, {"text", "typed"}},
              Json{{"role", "listitem"}, {"ref", "l"}, {"text", "Card A"}},
              Json{{"role", "listitem"},
                   {"ref", "o"},
                   {"children",
                    Json::array{
                        Json{{"role", "generic"}, {"ref", "p"}, {"text", "Card B"}},
                        Json{{"role", "generic"}, {"children", Json::array{"Medium", "Ravi"}}}}}},
              Json{{"role", "generic"},
                   {"name", "Agree"},
                   {"ref", "m"},
                   {"cursor", "pointer"},
                   {"children",
                    Json::array{Json{{"role", "checkbox"}, {"name", "Agree"}, {"ref", "n"}}}}},
              Json{{"role", "button"}, {"name", "Gone"}, {"ref", "k"}, {"hidden", true}}})};
      const auto refs = [&](const char* name) {
        std::string out;
        for (const auto& match : suitecut::controls_named(page, name).found) out += match.ref;
        return out;
      };
      const std::pair<const char*, const char*> cases[]{
          {"button \"Save\"", "i"},
          {"'Save'", "i"},
          {"button save", "i"},
          {"Save as", "h"},
          {"Sign in Google", "g"},
          {"button \"Pay\"", "abc"},
          {"button \"Pay\" in \"Bills\"", "ab"},
          {"button \"Pay\" in \"Due\"", "b"},
          {"Pay in heading Refunds", "c"},
          {"button \"Open\" in \"EX-2\"", "d"},
          {"Open in EX-21", "e"},
          {"button \"Open\" in listitem \"EX-2\"", "d"},
          {"button in dialog", "f"},
          {"button \"Leave\" in \"Sure?\"", "f"},
          {"button \"Pay\" in e99", ""},
          {"button \"Open\" in \"Refunds\" in \"EX-21\"", "e"},
          {"\"Find\"", "j"},
          {"\"typed\"", ""},
          {"\"Agree\"", "n"},
          {"generic \"Agree\"", "m"},
          {"\"Card A\"", "l"},
          {"text \"Card A\"", "l"},
          {"button \"Card A\"", ""},
          {"\"Card\"", ""},
          {"text \"Card B Medium Ravi\"", "o"},
          {"link \"Save\"", ""},
          {"\"Gone\"", ""}};
      for (const auto& [name, wanted] : cases)
        check(refs(name) == wanted, (std::string(name) + " chose " + refs(name)).c_str());
      const auto two = suitecut::controls_named(page, "button \"Open\"");
      const auto nameless = suitecut::controls_named(
          Json::array{
              holder("navigation", "", Json::array{control("Rota", "a")}),
              holder("article", "",
                     Json::array{text("Long words"), heading("Plan", 2), control("Rota", "b")})},
          "Rota");
      check(nameless.found.size() == 2 &&
                nameless.found[0].line == "button \"Rota\" [ref=a] in navigation" &&
                nameless.found[1].line == "button \"Rota\" [ref=b] in article \"Plan\"",
            "Two controls of one name are told apart by what is around them");
      check(two.exact && two.found.size() == 2 &&
                two.found[0].line == "button \"Open\" [ref=d] in listitem \"EX-2\"",
            two.found.empty() ? "none" : two.found[0].line.c_str());
      check(!suitecut::controls_named(page, "Save as").exact,
            "Part of a name passed for all of it");
      const auto none = suitecut::controls_named(page, "button \"Pay\" in \"EX-2\"");
      check(none.found.empty() && none.elsewhere.size() == 3,
            "A name in the wrong place does not say where it is");
      const auto buttons = suitecut::controls_named(
          page, "Save", [](const Json& node) { return node.at("role") == Json("textbox"); });
      check(buttons.found.empty() && buttons.elsewhere.size() == 1, "A filter was not asked");
      for (const auto* bad :
           {"", " ", "button \"Open", "button \"Open\" by \"EX-2\"", "\"Open\" in ", "\"\""})
        rejects([&] { suitecut::check_control_name(bad); });
    }
    std::cout << "Compact and outline observation bounds, UTF8, privacy, filtering and semantic "
                 "differences passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
