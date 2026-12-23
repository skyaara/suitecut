// SPDX-License-Identifier: MIT
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "suitecut/agent.hpp"
#include "suitecut/credentials.hpp"

namespace suitecut {
// Persistent, synchronous tool surface for an agent supplied by the host.
// Calls are serialized by the host. This object borrows Browser; destroy it first.
// No model, Node runtime, daemon, or callback thread is created here.
// How long a call that types its text a key at a time may need for that text; 0 for any other.
Timeout typing_time(const std::string& tool, const Json& arguments);

class AgentDriver {
 public:
  explicit AgentDriver(Browser& browser);
  ~AgentDriver();
  AgentDriver(const AgentDriver&) = delete;
  AgentDriver& operator=(const AgentDriver&) = delete;
  static Json tools();
  // Host-controlled vault configuration; agent tools never receive its master key.
  void set_credential_vault(std::shared_ptr<CredentialVault> vault);
  // Where `pages new` with `profile` finds that saved profile's context. The
  // engine allows one context per saved profile at a time, so drivers that
  // share an engine share these; without it, the driver keeps its own.
  using ProfileContexts = std::function<const Context&(const std::string& profile)>;
  void set_profile_contexts(ProfileContexts contexts);
  // The FFmpeg and ffprobe the recording tool uses when a call names none,
  // such as the pair a runtime bundles. An empty path keeps the default,
  // /usr/bin/ffmpeg or /usr/bin/ffprobe.
  void set_media_tools(std::string ffmpeg, std::string ffprobe);
  // The URL schemes the navigate tool and `pages new` open. Empty (the default) opens any; a
  // host whose agents must not read local files through the address bar leaves `file` out.
  void set_url_schemes(std::set<std::string> schemes);
  // With a root, every file a tool call names (upload, image_compare, download,
  // recording, tracing, profiler, a batch's uploads and the fields of raw
  // commands) must be in it, as FilesRoot checks, or the call throws PathRefused
  // before anything is sent. Null (the default) takes paths as given, for a
  // host's own calls. A session sets it for each call by its caller's role.
  void set_files_root(std::shared_ptr<const FilesRoot> root);
  const FilesRoot* files_root() const { return files_root_.get(); }
  Json call(const std::string& tool, const Json& arguments = Json::object{});
  // Serialized, page-scoped calls only. Caps the native operation and nested
  // wait/batch budget; never changes the caller's persistent page timeout.
  Json call_with_timeout(const std::string& tool, const Json& arguments, Timeout timeout);
  // The active page's watch of the requests an action starts (the engine's "requests" command);
  // throws on a backend that keeps none.
  Json page_requests(const Json& fields, Timeout timeout) const;
  // What a field holds after input: {kept} when it is `wanted` (or contains it, when not `whole`),
  // else also its value, or only the length of a password, card number or code.
  Json field_after(const Json& target, const std::string& wanted, bool whole, Timeout) const;
  // `pages new` for an embedding app's remote-layer view: the engine makes
  // the page a native window it shares as a Core Animation layer (macOS).
  // Not part of the tool's published schema, so agents can't ask for one.
  Json open_layer_page(const Json& arguments);
  // Drops a page the engine has already closed (its page-closed event), with
  // its refs and context. Unknown IDs are ignored; the main page cannot be
  // forgotten.
  void forget_page(int id);
  // The page that was active when it closed without being asked to (window.close(), or a person
  // closed it), until closed_page_told or another page is chosen; 0 when there is none. The page
  // that was active before it is active by then.
  int closed_page();
  void closed_page_told() { closed_ = 0; }

 private:
  void DropIncognitoPage(int id);
  // Drops the pages the browser says have closed.
  void DropClosed();
  // Drops what is kept of a page that closed without being asked to.
  void Gone(int id);
  void Activate(int id);
  // Takes a page out of the order; if it was active, the page active before it is active again.
  void Deactivate(int id);
  void RetireIncognito();
  void CheckUrl(const std::string& url) const;
  Json ConfinePaths(const std::string& tool, const Json& arguments) const;
  std::shared_ptr<const FilesRoot> files_root_;
  std::set<std::string> schemes_;
  Json RecordingCommand(const Page& page, const Json& fields);
  std::shared_ptr<CredentialVault> vault_;
  bool layer_page_ = false;  // set only for open_layer_page's call
  std::string ffmpeg_, ffprobe_;
  // SuiteCut's engine names a recording by an ID that its later actions must
  // carry, and records one at a time per page; the tool keeps that ID here.
  std::map<int, std::string> recordings_;
  Browser& browser_;
  std::shared_ptr<Transport> transport_;
  std::map<int, Context> contexts_;  // Only SDK-owned contexts for attached browsers.
  // `pages new` with `profile` opens in that saved profile's context, one per
  // profile, kept while the driver lives. With `incognito`, in one
  // off-the-record context that is dropped with its last page.
  std::map<std::string, Context> profiles_;
  ProfileContexts shared_profiles_;
  std::optional<Context> incognito_;
  std::set<int> incognito_pages_;
  std::map<int, Page> pages_;
  std::map<int, Request> pending_;
  std::map<int, Json> snapshots_;
  int active_ = 1;
  std::vector<int> order_{1};  // The pages that have been active, the active one last.
  int closed_ = 0;
  bool attached_ = false;
};
}  // namespace suitecut
