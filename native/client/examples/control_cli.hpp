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
// Why a call to `name` is refused when `catalog` has no such tool, and what it does have.
std::string not_selected(const std::string& name, const Json& catalog);
// An act, wait or observe result for a model to read: the same facts without the fields that say
// everything went as asked, and with a line on what an outline of changes leaves out. `whole` is
// how to read the whole page. A field left out means: delivered, completed, kept; the page has yet
// to show that the task is done.
Json brief_reply(Json result, const std::string& whole);
// An agent that has looked at a page before gets what changed in it, unless it says otherwise
// (delta:false) or looks something up (query).
Json changes_by_default(const std::string& tool, Json arguments);
// Explicit, exclusive output. Screenshots are decoded; other results are JSON.
// With a files root (the session's) the file must be a new one in it.
Json save_output(const Json& reply, const std::string& path, const std::string& files_root = {});
}  // namespace suitecut::control
