// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "suitecut/browser.hpp"

namespace suitecut {
enum class AgentActionStatus { succeeded, failed, skipped };
enum class AgentExecution { not_sent, completed, outcome_unknown };
enum class AgentEffect { unverified, confirmed, unconfirmed };
enum class AgentPhase { validation, action, verification, observation };
enum class AgentErrorCode {
  invalid_batch,
  action_failed,
  observation_failed,
  verification_failed,
  budget_exceeded,
  path_refused  // a path outside the batch's files root (AgentBatchOptions::files_root)
};
struct AgentError {
  AgentErrorCode code;
  std::string message;
  std::optional<std::size_t> index;
  AgentPhase phase = AgentPhase::action;
};
struct AgentEvidence {
  std::string kind;
  bool matched = false;
};
struct AgentActionResult {
  std::size_t index = 0;
  std::string action;
  AgentActionStatus status = AgentActionStatus::skipped;
  AgentExecution execution = AgentExecution::not_sent;
  Json value;
  std::optional<AgentError> error;
  AgentEffect effect = AgentEffect::unverified;
  std::optional<AgentEvidence> evidence;
};
// How a tool uses a file it names.
enum class FileUse {
  read,      // an existing regular file, such as an upload
  create,    // a new file: one that is already there is never replaced
  directory  // an existing directory, or a new one made in its parent
};
// A file path an agent named that its files root does not allow. code is the
// typed error the session service answers with.
class PathRefused : public std::invalid_argument {
 public:
  using std::invalid_argument::invalid_argument;
  static constexpr const char* code = "path_refused";
};
// The one directory an agent's files may be in. Every path an agent's tool call
// names, for the files it uploads or the downloads, recordings, traces, image
// diffs and screenshots it writes, is checked here before the engine sees it:
// - a relative path is taken in the root; an absolute one must be in it;
// - a path with a .. component is refused, whatever it would reach;
// - the parent is resolved with every symbolic link in it, and must still be in
//   the root, so a link inside the root does not lead out of it;
// - the file itself must not be a symbolic link: an existing file is opened with
//   O_NOFOLLOW, and a new file must not exist yet (the engine and the service
//   create it exclusively where they can).
// A host's own calls are not checked: hosts name files anywhere, as before.
// Nor are the raw tools (the devtools group's devtools and submit, and command,
// bidi and a batch's command action, which only `all` has): they reach every
// engine command and DevTools method, files and a person's prompts included,
// and no list of field names can hold them to a directory. A host gives them
// only to an agent it trusts with the machine's files.
class FilesRoot {
 public:
  // An absolute directory. One that is missing is made, mode 0700, in a parent
  // that exists. The root is kept resolved (a link to it is followed once here).
  explicit FilesRoot(const std::string& directory);
  const std::string& path() const { return root_; }
  // The resolved absolute path for |supplied|, or PathRefused saying why.
  std::string check(const std::string& supplied, FileUse use) const;
  // A feature tool's fields (download, recording, tracing, profiler) with
  // every file they name checked and replaced by its resolved path; a program
  // path (ffmpegPath, ffprobePath) is refused, being the host's to name. Other
  // families are returned as they are: raw commands are not checked (see below).
  Json check_command(const std::string& family, const Json& fields) const;

 private:
  std::string root_;
};
struct AgentBatchOptions {
  std::size_t max_actions = 0;  // Optional action-count limit; 0 means no limit.
  std::size_t max_bytes = 0;    // Optional serialized-batch byte limit; 0 means no limit.
  bool final_observation = true;
  Timeout max_duration{60000};  // Whole batch, including readbacks/observation; 1..300000 ms.
  // When set, upload files are checked against it before any dispatch; a
  // refusal fails the batch with path_refused. Its command actions are raw and
  // not checked (see FilesRoot). Not owned.
  const FilesRoot* files_root = nullptr;
};
struct AgentBatchResult {
  bool ok = false;
  std::vector<AgentActionResult> actions;
  std::optional<AgentError> error;
  std::optional<Json> observation;
  std::optional<AgentError> observation_error;
  Json json() const;
};
// Canonical actions are objects with an "action" name. Supported actions:
// navigate(url, waitUntil?), fill(target,value), click(target),
// press(key,target?), check(target,checked?), select(target,values[]),
// pointerClick(x,y), insertText(text), observe(boxes?,depth?).
// Also: hover/focus/clear/scrollIntoView(target), type(target,value),
// wait(target,state?), upload(target,files[]), back/forward/reload(waitUntil?),
// evaluate(expression), command(family,fields). Generic commands remain scoped
// to the same page and batch deadline; backend-specific unsupported fields fail.
// Targets: {kind:ref|css|role|text|label|placeholder|testid,value:string,name?,exact?,nth?}.
// name is role-only; exact is role/text/label-only; nth is optional >=0.
// Each action may have one expect: {kind:inputValue|text|count, target, value}
// or {kind:url,value}. Values are strings for inputValue/url, string or null
// for textContent (text), and nonnegative integers for count. Checks read once.
// confirmed means this supplied postcondition matched, not task completion.
// Evidence records only kind/matched; expected and observed values are omitted.
// All shapes, types and any caller-set size limits are validated before any dispatch.
// Actions execute in order, stop at the first failure, and are never retried.
// One invocation can replace multiple agent tool calls; this does not make
// engine commands atomic or pipeline dependent UI mutations concurrently.
// completed means the engine acknowledged success. Existing Page exceptions
// do not expose transport admission, so every dispatched failure is conservatively
// outcome_unknown, including timeouts. Inspect/reobserve before repeating it.
// A failed postcondition keeps execution=completed and stops later actions.
// Final observation runs after execution/failure if the batch budget permits.
// Validation errors never observe or otherwise touch the browser.
// Synchronize use with other commands mutating the same Page.
class Agent {
 public:
  static AgentBatchResult run(const Page& page, const Json& actions,
                              AgentBatchOptions options = {});
};
}  // namespace suitecut
