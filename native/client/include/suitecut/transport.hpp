// SPDX-License-Identifier: MIT
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace suitecut {
class Json;
enum class BrowserBackend { cef, chromium, firefox };
struct LaunchOptions {
  std::string executable;
  BrowserBackend backend = BrowserBackend::cef;
  // Attach to a caller-owned debugging port or ws(s):// browser endpoint.
  // HTTP(S) endpoints discover /json/version. Empty owns a local launch.
  std::string cdp_endpoint;
  // Applied to discovery and WebSocket upgrades; never logged by the wire.
  std::map<std::string, std::string> connect_headers;
  // TLS always verifies the peer chain and hostname/IP. Empty CA uses system
  // trust. Client certificate and private key must be supplied together (PEM).
  std::string tls_ca_file, tls_client_certificate, tls_client_key;
  std::string profile;  // Empty creates an owned temporary profile.
  std::vector<std::string> arguments;
  int width = 1280, height = 720;
  // Device pixels per CSS pixel for the SuiteCut engine: 1 or 2. A viewer on
  // a Retina display draws a page at 2 without scaling it.
  int scale = 1;
  double frames_per_second = 60;
  bool headless = true;
  // The SuiteCut engine keeps every response body readable after the fact through a second
  // network agent. A host that will not read bodies can turn that off: each response is then
  // handled once, and body reads that need it fail saying so.
  bool response_bodies = true;
  // Every event waits in the transport's queue until poll() takes it. A host that never polls
  // sets this to false: events are dropped as they arrive instead of piling up, and the SuiteCut
  // engine neither sends request and response events, which are most of the stream, nor keeps
  // them for an event wait; such a wait fails saying so. Everything poll() delivers is dropped,
  // not only those: a route's paused request, a dialog, a binding call and a request body's
  // bytes arrive as events too, so a host that sets a route or handles dialogs keeps this on.
  // SuiteCut engine only; the Chromium and Firefox backends ignore it.
  bool events = true;
  // A host that polls events but reads no request or response event among them (it answers
  // routes, dialogs and popups) sets this to false: the SuiteCut engine then neither sends those
  // events nor keeps them for an event wait or a read by request id. It keeps each one for the
  // page's lifetime otherwise, so the browser process grows with a page's traffic: eight busy
  // news and shopping sites cost about 400 MB once loaded and 18 MB more each minute idle.
  // SuiteCut engine only; false `events` turns this off too.
  bool network_events = true;
  std::chrono::milliseconds startup_timeout{30000};
  std::chrono::milliseconds shutdown_timeout{5000};
  // Optional caller limits; 0 (the default) means no limit. SuiteCut adds
  // none of its own: CEF, Chromium and Firefox enforce theirs.
  std::size_t max_pending = 0;
  std::size_t max_event_bytes = 0;
  std::size_t max_payload_bytes = 0;
  // SuiteCut engine only: an alert, confirm or prompt waits for Page::handle_dialog (the
  // engine dismisses it after 30 s) and Page::dialogs lists the ones waiting. Off by default:
  // the engine then answers each at once, as a browser with dialogs suppressed does (confirm
  // is false, prompt is null). The Chromium and Firefox backends always hold them.
  bool hold_dialogs = false;
  // SuiteCut engine only, with hold_dialogs: a command that waits for the page (a click, a read,
  // a wait) fails with the code "dialogOpen" as a dialog opens, and at once while one is open. For
  // a program that does one thing at a time, such as an agent. Off by default: the command goes on
  // when another thread has answered the dialog, and otherwise runs out of time.
  bool dialogs_end_commands = false;
  // SuiteCut engine only: also send "host" packets (loading state, title,
  // cursor, IME composition range) for a window that shows its pages. Off by
  // default, so a client that does not read them never receives them.
  bool host_events = false;
  // SuiteCut engine only: hide every page nothing needs (no viewer, frame
  // subscriber, recording, stream, trace screenshots or command in progress),
  // as Chrome does with background tabs: it stops painting and its timers are
  // throttled. Any command shows its page again before it runs. Off by
  // default, so recordings and tests keep every page drawing at full speed.
  bool hide_background_pages = false;
};
struct Packet {
  std::string header;
  std::vector<std::uint8_t> payload;
};
// A command the browser refused or did not finish. what() is its message, for people; the rest is
// for the program: with the SuiteCut engine every failed action says why in one of the codes below
// and, when it is certain, that nothing reached the page. A backend that does not know leaves
// them empty.
class CommandError : public std::runtime_error {
 public:
  explicit CommandError(const std::string& message) : std::runtime_error(message) {}
  // From a response's header whose ok is false.
  static CommandError from(const Json& header);
  // The header's `failure` object; empty when there is nothing to say.
  Json failure() const;
  // staleReference, notFound, ambiguous, covered, hidden, disabled, offscreen, moving, readOnly,
  // notFocusable, optionMissing, optionDisabled, notApplicable, pageClosed, dialogOpen or timeout;
  // empty for the rest.
  std::string code;
  std::string waiting_for;  // what the action was still waiting for, in words
  bool timed_out = false;   // its deadline ended it
  bool not_sent = false;    // no input was sent, so the action changed nothing
};
struct Request {
  int id = 0;
  std::future<Packet> result;
};
struct ClientStats {
  std::uint64_t commands = 0, responses = 0, dropped_events = 0;
  // Network bodies dropped on their own (bad, stalled or unacknowledged); the
  // transport stays open.
  std::uint64_t dropped_bodies = 0;
  std::size_t pending = 0, queued_event_bytes = 0;
};
// Thread-safe requests and event polling. No application callback runs on the
// reader thread. Futures own response buffers; event queue storage is bounded
// only by a caller-set max_event_bytes.
class Transport {
 public:
  static std::shared_ptr<Transport> launch(const LaunchOptions& options);
  ~Transport();
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  // JSON object with command/pageId/fields; version and id are assigned here.
  Request submit(std::string fields_json,
                 std::chrono::milliseconds timeout = std::chrono::milliseconds{30000});
  Request submit_json(Json fields,
                      std::chrono::milliseconds timeout = std::chrono::milliseconds{30000});
  Packet call(std::string fields_json,
              std::chrono::milliseconds timeout = std::chrono::milliseconds{30000});
  Packet call_json(Json fields,
                   std::chrono::milliseconds timeout = std::chrono::milliseconds{30000});
  void cancel(int request_id);
  std::optional<Packet> poll(std::chrono::milliseconds timeout = std::chrono::milliseconds{0});
  Packet ready() const;
  Packet wait_ready(int page_id,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds{30000});
  // Whether the browser has said that this page closed. Its event and the replies to the page's
  // last commands come in order, so after a command fails this says whether that is why.
  bool page_closed(int page_id) const;
  ClientStats stats() const;
  // The SuiteCut engine's process, for a viewer that checks who sent it a
  // frame. Empty for an attached or CDP/BiDi browser.
  std::optional<int> process_id() const;
  void close();

 private:
  struct Impl;
  explicit Transport(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};
}  // namespace suitecut
