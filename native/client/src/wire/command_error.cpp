// SPDX-License-Identifier: MIT
#include "connection.hpp"
#include <exception>
#include <functional>
#include <string>
#include <string_view>

namespace suitecut {
CommandError CommandError::from(const Json& header) {
  CommandError out(header.contains("error") && header.at("error").is_string()
                       ? header.at("error").as_string()
                       : "Native command failed");
  if (!header.contains("failure") || !header.at("failure").is_object()) return out;
  const auto& failure = header.at("failure");
  const auto text = [&](const char* key) {
    return failure.contains(key) && failure.at(key).is_string() ? failure.at(key).as_string()
                                                                : std::string{};
  };
  out.code = text("code");
  out.waiting_for = text("waitingFor");
  out.timed_out = failure.contains("timedOut") && failure.at("timedOut") == Json(true);
  out.not_sent = text("input") == "notSent";
  return out;
}
Json CommandError::failure() const {
  Json out = Json::object{};
  if (!code.empty()) out["code"] = code;
  if (!waiting_for.empty()) out["waitingFor"] = waiting_for;
  if (timed_out) out["timedOut"] = true;
  if (not_sent) out["input"] = "notSent";
  return out;
}
namespace detail {
Json failure_of(const std::exception& error) {
  const auto* command = dynamic_cast<const CommandError*>(&error);
  if (!command) return Json{};
  auto failure = command->failure();
  return failure.as_object().empty() ? Json{} : failure;
}
Json before_input(const std::function<Json()>& look) {
  try {
    return look();
  } catch (const std::exception& error) {
    CommandError unsent(error.what());
    unsent.not_sent = true;
    // shared/dom_driver.h throws this in the page, so its text is all that comes back.
    if (std::string_view(error.what()).find("Native snapshot reference is stale or unavailable") !=
        std::string_view::npos)
      unsent.code = "staleReference";
    throw unsent;
  }
}
}  // namespace detail
}  // namespace suitecut
