// SPDX-License-Identifier: MIT
#pragma once
#include <functional>
#include <optional>
#include <string>
#include "suitecut/browser.hpp"

namespace suitecut {
// Code mode: instead of one tool call per step, an agent writes JavaScript
// that calls the tools as `await browser.NAME(args)`, with its own loops,
// conditions and variables, and gets back only what the script returns.

// TypeScript declarations of a tool catalogue (agent_tool_catalog,
// AgentDriver::tools or SimpleAgent::tools) as scripts see it: the `browser`
// object with one method per tool, `sleep` and `console`.
std::string code_api(const Json& catalog);
// The `code` tool for a catalogue. Its description carries code_api(catalog),
// so a model that is given this one tool knows every call it can make.
Json code_tool(const Json& catalog);

// Runs scripts in the browser's own JavaScript engine, in an empty page of a
// context of its own: not in a website's page, and no engine is embedded
// here. The page is created on first use and kept, so globalThis lasts from
// one run to the next. Synchronous; calls are serialized by the host. Borrows
// Browser: destroy this first.
class CodeRunner {
 public:
  // How a script's `browser.NAME(arguments)` reaches a tool. The host decides
  // which tools that covers; an exception becomes the script's rejection.
  using Call = std::function<Json(const std::string& tool, const Json& arguments)>;
  explicit CodeRunner(Browser& browser);
  ~CodeRunner();
  CodeRunner(const CodeRunner&) = delete;
  CodeRunner& operator=(const CodeRunner&) = delete;
  // `arguments` is the code tool's input: `code`, the body of an async
  // function, and optionally `timeoutMs` for the whole run (default 60000).
  // Returns {ok, result | error, logs, calls, durationMs}. A script that
  // throws or runs out of time is ok:false, not an exception; what its tool
  // calls already did stays done. A run that times out loses the page, and
  // with it globalThis; so does one whose code navigates its own page away,
  // which ends the run: nothing is asked of, or told to, a page that is no
  // longer the runner's own.
  Json run(const Json& arguments, const Call& call);
  // Closes the script page and its context. The next run starts a new one.
  void reset() noexcept;

 private:
  Page& Sandbox();
  Browser& browser_;
  std::optional<Context> context_;
  std::optional<Page> page_;
};
}  // namespace suitecut
