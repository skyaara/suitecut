// SPDX-License-Identifier: MIT
#pragma once
#include "suitecut/json.hpp"
#include <string>
#include <vector>

namespace suitecut::control {
Json cli_request(const std::vector<std::string>& words, Json observe_options,
                 const std::string& response = "changes");
// Reads the observation option at words[at], and its value when it has one, into options. False,
// with nothing changed, when the word there is no such option.
bool observation_option(const std::vector<std::string>& words, std::size_t& at, Json& options);
std::string cli_help();
// Explicit, exclusive output. Screenshots are decoded; other results are JSON.
// With a files root (the session's) the file must be a new one in it.
Json save_output(const Json& reply, const std::string& path, const std::string& files_root = {});
}  // namespace suitecut::control
