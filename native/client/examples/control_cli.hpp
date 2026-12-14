// SPDX-License-Identifier: MIT
#pragma once
#include "suitecut/json.hpp"
#include <string>
#include <vector>

namespace suitecut::control {
Json cli_request(const std::vector<std::string>& words, Json observe_options,
                 const std::string& response = "changes");
std::string cli_help();
// Explicit, exclusive output. Screenshots are decoded; other results are JSON.
// With a files root (the session's) the file must be a new one in it.
Json save_output(const Json& reply, const std::string& path, const std::string& files_root = {});
}  // namespace suitecut::control
