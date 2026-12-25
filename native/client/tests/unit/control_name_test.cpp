// SPDX-License-Identifier: MIT
// A control's name with many places. Words without quotes read two ways at each place, so a name
// of thirty places has 2^30 readings: they are tried against the page, not written out first.
#include "suitecut/observation.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

using suitecut::Json;
namespace {
void check(bool value, const std::string& message) {
  if (!value) throw std::runtime_error(message);
}
Json control(const char* role, const char* name, const char* ref) {
  return Json{{"role", role}, {"name", name}, {"ref", ref}};
}
Json holder(const char* role, const char* name, Json::array children, const char* ref = "") {
  Json node{{"role", role}, {"name", name}, {"children", std::move(children)}};
  if (*ref) node["ref"] = ref;
  return node;
}
std::string refs(const Json& page, const std::string& name) {
  std::string out;
  for (const auto& match : suitecut::controls_named(page, name).found) out += match.ref;
  return out;
}
std::string places(const std::string& control, const std::string& place, int count) {
  auto name = control;
  for (int i = 0; i < count; ++i) name += " in " + place;
  return name;
}
}  // namespace
int main() {
  try {
    const auto started = std::chrono::steady_clock::now();
    // Both readings of the place hold the link: a region called "button a", and in it a button
    // called "a". No reading can be dropped for leaving nothing, at any of the places.
    const Json page = Json::array{holder(
        "main", "",
        Json::array{
            holder("region", "button a",
                   Json::array{holder("button", "a", Json::array{control("link", "x", "c")}, "p")}),
            holder("region", "other", Json::array{control("link", "x", "d")})})};
    check(refs(page, "x") == "cd", "The page's two links: " + refs(page, "x"));
    check(refs(page, "x in button a") == "c", "One place: " + refs(page, "x in button a"));
    const auto thirty = places("x", "button a", 30);
    suitecut::check_control_name(thirty);
    check(refs(page, thirty) == "c", "Thirty places that all hold it: " + refs(page, thirty));
    // The same with a role before the control, which doubles the readings once more.
    const auto with_role = places("link x", "button a", 30);
    check(refs(page, with_role) == "c", "A role and thirty places: " + refs(page, with_role));
    // The last place holds neither link, whichever way the ones before it were read.
    const auto wrong = thirty + " in button b";
    const auto none = suitecut::controls_named(page, wrong);
    check(none.found.empty() && none.elsewhere.size() == 2,
          "A place that is not there leaves nothing, and says where the name is");
    // Places only the second reading finds: a button called "a" with no region around it.
    const Json plain = Json::array{
        holder("main", "",
               Json::array{holder("button", "a", Json::array{control("link", "x", "c")}, "p"),
                           control("link", "x", "d")})};
    check(refs(plain, thirty) == "c", "Thirty places read as a role: " + refs(plain, thirty));
    // And a quoted place among them is read one way only.
    const auto mixed = places("x", "button a", 15) + " in \"other\"";
    check(refs(page, mixed).empty(), "A quoted place that does not hold it: " + refs(page, mixed));
    const auto quoted = places("\"x\"", "\"a\"", 30);
    suitecut::check_control_name(quoted);
    for (const auto& bad : {quoted + " by \"b\"", quoted + " in \"\"", places("x", "\"a", 30)}) {
      bool rejected = false;
      try {
        suitecut::check_control_name(bad);
      } catch (const std::invalid_argument&) {
        rejected = true;
      }
      check(rejected, "A name written wrong was taken: " + bad);
    }
    const auto took = std::chrono::steady_clock::now() - started;
    check(took < std::chrono::seconds(5), "Names of many places took the time of every reading");
    std::cout << "Control names of many places passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
