# Changelog

## Unreleased

Three of 0.1.2's known issues, which the EBA benchmark found, are fixed on
`main`:

- Controls inside a closed shadow root are in an agent's observation and take
  actions by their refs. No script can reach a closed root, so before each
  snapshot the engine asks DevTools for the page's markup with every shadow
  root in it and counts the closed ones. When that count differs from the
  roots it holds, it reads their identities and keeps them for as long as the
  document lives. A closed root is found on the first snapshot after it is
  attached, on any element. Locators (role, text, CSS) reach into the closed
  roots the engine holds, which are those of the document's last snapshot; a
  locator on a page that was never observed does not.
- Controls and text under an `inert` element are left out of observations,
  ARIA snapshots and role locators, as Chromium leaves them out of its
  accessibility tree. A modal dialog inside an inert element stays, since a
  person can still use it. What an open modal dialog covers is still listed.
- `observe` with `interactive` keeps page text where two or more controls have
  one role and name, such as an "Edit" button in every row or an "Add to cart"
  on every card: each keeps the text of the smallest part of the page around
  it that has any and holds no other of them. Other text is still left out.

## 0.1.2 alpha (native) — 2026-12-12

Published as the GitHub pre-release
[`native-v0.1.2`](https://github.com/skyaara/suitecut/releases/tag/native-v0.1.2)
for macOS arm64, with the two SDK archives, the embed kit, the runtime and
their `SHA256SUMS`. Built and checked from commit `bf9850fb`. It adds
shared sessions that an app and its agents use together, with views, roles
and grants; agent observations as an outline with refs that stay good; code
mode; saved profiles; and the fixes that the EBA benchmark led to. The [release record](docs/releases/0.1.2-alpha.md)
names the commit, the archives and the checks. Not notarized: Gatekeeper
blocks a downloaded copy of the runtime's or the embed kit's app until it is.

Known issues:

- Controls inside a closed shadow root are not in an agent's observation.
- Controls under an `inert` element are still in the observation.
- `observe` with `interactive` leaves out the text of table cells, so
  buttons with one name in different rows cannot be told apart from it. The
  default observation has the text.
- On the engine the agent's `network` tool has only `harStart`, `harStop`
  and `exportHar`, and `initScript`, `tracing` and `profiler` fail with
  "Unknown native command".
- A click whose handler opens a dialog before it returns comes back only at
  its deadline, with `dialogOpen`.
- A HAR or trace still holds response bodies when the session was started
  with response bodies off.
- A tab keeps the scale of the last view that showed it when the host
  disconnects without detaching the view.
- An agent's `upload` takes any path the session's user can read.
  `--allow-schemes` given to a named session that is already running is
  ignored.
- Four animating tabs left open cost about two thirds of one core in the EBA
  cost track, more than the other four tools measured.
- Software VP9 (`.webm`) kept 79 distinct FPS at 3840×2160 when asked for
  120; `.mp4` kept 120.
- The runtime's engine is the official CEF build, so pages cannot play
  H.264, AAC or HEVC.

- EBA, a benchmark for browsers that agents control inside another program,
  is in [`benchmarks/eba`](benchmarks/eba/README.md): 36 scripted control
  tasks, what a snapshot shows of a page, what a session costs, what an agent
  can read without being given it, and 12 tasks a language model does through
  each tool. It runs offline against its own site, grades from what the page
  reports to the server, and has drivers for Suitecut, Playwright MCP, Chrome
  DevTools MCP, agent-browser and browser-use. `benchmarks/eba/results` holds
  the run published on the site.
- `Page::storage_state` and `Page::restore_storage_state` work on the
  engine. They name their page, and the engine accepted only a context id, so
  they failed with "Native browser context is closed or unknown"; the agent's
  `state` tool, which calls them, failed the same way, and its `storage` tool
  failed with "Unknown native command". The engine now takes the page's
  context, as the Chromium and Firefox backends do, and the `storage` tool
  reads and restores the same state. `cpp.features-network` covers both.
- Raw protocol access is no longer in the `debug` group. The `devtools` tool
  (any DevTools protocol command) and `submit`, `result` and `cancel` (an
  engine command of any family, raw DevTools among them) are a group of their
  own, `devtools`, that no session has by default. They were the default tools
  that reached what the other groups gate: any cookie, HttpOnly ones included,
  any response body, request interception, and switching off the tracking the
  engine's waits rely on. `debug` keeps `evaluate`, `console`, `initScript`,
  `events`, `emulation`, `tracing` and `profiler`. To give agents raw access,
  start the service with it (`suitecut-session --tools
  core,debug,media,devtools`, or `SC_SESSION_DEVTOOLS` in
  `sc_session_options.flags`) and name `devtools` in the agent's grant: an
  agent that joins without a grant gets the session's other groups and never
  this one. `suitecut-native-control --tools devtools` and `--tools all`
  select it for the CLI and MCP, and the CLI keeps response bodies and events
  for it. A session started with `devtools` keeps response bodies too.
- Session protocol 0 has no roles or grants, so it stops short of raw
  protocol tools: a protocol 0 call to `devtools`, `submit`, `result` or
  `cancel`, or to `command`, `batch` or `bidi` in a session started with
  `all`, is refused with `forbidden`, and its `catalog` leaves them out. The
  same holds for a protocol 1 agent that joined without a grant and for a
  grant of `all`: only a grant that names `devtools` gives an agent these
  tools. Protocol 1 hosts have every tool of the session.
- A frame from another site could be missing from every snapshot of a page.
  When the frame moved to its own process, a late notice from the page's
  session (for a DOM world asked for just before the move) took the frame
  back, and the page's swap notice then cleared its context for as long as
  the document lived. On a cold first load of a page with one such frame this
  happened in 5 of 6 loads, and in 1 of 24 warm ones. The engine now keeps a
  frame with the session of its own process while that process is attached.
- A grant gives the groups it names that the session has, and the agent's
  `hello` lists them. A grant naming a group the session was started without
  was accepted and listed that group, though the agent never had its tools.
- The agent's `navigate` tool and `pages new` open only the URL schemes the
  host allows. In a shared session they follow `--allow-schemes`, as
  `tabs.open` does (http and https unless the host says otherwise); an agent
  could navigate a tab to a `file:` URL and read the file. For
  `suitecut-native-control` the default is http, https, about and data, and
  `--allow-schemes LIST` changes it. `AgentDriver::set_url_schemes` is the
  library call; a driver without one opens any URL, as before. A crashed
  tab's recovery, which opens the URL of the `navigate` that recovers it,
  checks the URL the same way.
- An agent can answer a page's alert, confirm or prompt on the engine.
  `suitecut-native-control` now starts the engine holding dialogs
  (`LaunchOptions::hold_dialogs`), `observe` with `mode: "dialogs"` lists the
  ones waiting and `act` with `action: "dialog"` answers the oldest; a dialog
  nobody answers is dismissed after 30 s. The engine used to answer every
  dialog itself (confirm was false, prompt was null) and both calls failed
  with "Invalid native dialog command". `Page::dialogs` and
  `Page::handle_dialog` work the same way for a C++ host that sets the option.
  A page's question before it is left (`beforeunload`) is not held: the
  navigation that raised it goes on, as before.
- Dragging one element onto another works on the engine: `act` with
  `action: "drag"` and `Locator::drag_to` failed with "Invalid native locator
  action".
- `pages` with `action: "list"` includes a tab the page opened by itself (a
  link with a target, `window.open`), so an agent can switch to it.
- A key press or click sent as the first thing on a page that was just
  opened is no longer lost. Chromium's paint holding keeps showing the last
  page after a navigation within one site until the new page paints, and
  drops input sent to the new page until then: about one key press in twelve
  on macOS, where the benchmark's keyboard-shortcut task found it. The engine
  now runs without paint holding on every platform, as it already did on
  headless Linux and as Playwright and Puppeteer do. A new page of the same
  site can show blank for a moment before its first paint.
  `cpp.features-network` presses a key right after 40 such navigations.
- The agent's `frames` tool, and `observe` with `mode: "frames"`, work on the
  engine: they failed with "Unknown native command". The answer is the
  page's frame tree in the shape of DevTools' `Page.getFrameTree`.
- An action stopped by a dialog says so. A page that opens a dialog inside
  the handler of a click stays stopped until the dialog is answered, so the
  click cannot report before its deadline. Where dialogs wait for the agent,
  `act` then fails with the code `dialogOpen` and lists the dialog, instead
  of a timeout and an observation that cannot be read.
- `suitecut-native-control --tools debug` gets events again, which its
  `events` tool reads; they were off for every tool set without `network`.
  An empty `--tools` value is refused instead of selecting every tool, and
  `--version` prints the version.
- A shared session draws a tab at scale 1 until a view shows it, then at the
  view's scale (`--scale`, 2 by default, or the view's own), and back to 1
  when the view detaches. A screenshot is at the tab's scale at that moment.
  The session keeps response bodies only when started with `network`,
  `devtools` or `all`, asks the engine for no request events
  (`LaunchOptions::network_events`), and closes the engine's unused first
  page when it starts.
- A page can go network-idle again after one of its documents was replaced
  while a request was still unanswered. Chromium reports no end for such a
  request, and the engine kept counting it as active on that frame, so every
  later `networkidle` wait on the page ran into its timeout. It happened on
  any navigation away from a page with a request in flight, in the same
  site, to another site, or after a navigation that failed. The engine now
  forgets a document's unanswered requests when its frame shows a new
  document or is detached. A new CEF suite case, `cpp.tracking-contract`,
  checks it along with the rest of what a host can rely on from console and
  request tracking: the console record per frame, navigation answers,
  network-idle waits, request events, headers, offline, credentials, routes
  and a HAR started late, in frames of the page's site and of another site,
  with request events on and off.
- A host can show a shared session's tab through the page's own Core
  Animation layers instead of copied frames (macOS). `tabs.open` with
  `sink: "remote-layer"` makes the tab a windowed page in an engine window
  that is never on screen; `view.attach` with `sink: "remote-layer"` and the
  host view's `screenRect` returns a `contextId` the host shows with a
  `CALayerHost`, and the window server composites the page into the host's
  window. `view.place` follows the host view as it moves, resizes or changes
  screens, `view.visible` hides and shows it, and `view.detach` revokes the
  id. The id stays the same through cross-site navigations, GPU process
  crashes and hiding. Keys, text, wheel phases and IME go in as native
  events. Menus: with `menus: true` context menus and `<select>` popups come
  to the host as `view.menu` events in a few milliseconds; without it they
  are native menus over the host's view, a context menu at the press the
  host forwarded, and only for the host's input, never an agent's. A menu
  closes with the view or the tab.
  `hello` lists `view.remoteLayer` to hosts only. On an Apple M4
  at 144 Hz, a click showed in the host's window 13 ms after it was sent
  (p50) against 25–35 ms through a 120 fps BGRA view, a key in 12 ms
  against 20–23, and an animated page ran at the display's 144 fps for about
  the engine CPU the BGRA view took at 120.

- A shared session's input no longer waits. A host may send `input.pointer`,
  `input.wheel`, `input.key` and `input.text` without an `id`: no reply, and
  each goes to the engine without waiting for the last (a failure comes back
  as an `input.failed` event); `input.batch` sends up to 1000 in order with
  one reply. Pointer and wheel go through CEF's own input instead of a
  DevTools call that waited for the renderer, so a request no longer costs a
  frame when events come faster than frames: 1000 moves sent at once reached
  the page in 81–88 ms as notifications, against 8.3 s before (the host
  waited 8.25 ms per event; now 0.02 ms). A 100 px wheel step scrolls in
  about 9 ms instead of 26. `input.wheel` takes a trackpad's `precise`,
  `phase` and `momentum`, and fractional deltas add up. Also new, for a
  host's window: `view.zoom` (Chrome's zoom steps or a factor), find in page
  (`find.start`, `find.next`, `find.previous`, `find.stop`, with
  `view.find` events counting matches), and native menus: a view attached
  with `menus: true` gets the page's context menu and `<select>` popups as
  `view.menu` events with their items, instead of no menu or a popup drawn
  into the frame, and answers with `menu.answer`. `hello` lists
  `input.notify`, `input.batch`, `input.wheel.phase`, `view.zoom`, `find`
  and `view.menus`. The engine's `cef` input backend now scrolls the right
  way: CEF's wheel deltas point the other way from DevTools'.

- A shared session's views get the frames their window needs, and get them
  sooner. `view.attach` takes `scale` (the window's backing scale, so a 1x
  display no longer gets 2x frames), `fps` (the display's rate; 120 by
  default, set with the new `--view-fps`) and `format`: `"nv12"` as before,
  or `"bgra"`, the page's own pixels at the exact size, tagged with its color
  space and copied on the CPU instead of converted on the GPU while CEF's
  paint thread waits. `view.resize` takes `scale` too, and `hello` lists
  `view.scale`, `view.fps` and `view.format.bgra`. Pages still paint only
  when they change, so a still page sends no frames at any rate. The frame
  message's timestamp is now when the engine got the paint. On an M-series
  Mac with an animated 1280x800 page, a view went from 60 fps at 2560x1600
  NV12 with the engine's share of each frame's latency at 3.0 ms (p50; p99
  4.6–5.1 ms) to 120 fps at 1280x800 BGRA in 0.84–0.90 ms (p99 1.4 ms), and
  the engine's CPU per frame from 6.9 ms to 4.3–4.7 ms. A 2x view at 120 fps
  in BGRA takes 1.9–2.2 ms. Protocol 0 views also run at `--view-fps`.

- Shared sessions hide the tabs nothing is using, as Chrome does with
  background tabs. A page stays drawn while a viewer shows it, a command or
  wait runs on it, a frame subscription, recording, stream or screenshot
  trace needs it, and for 30 seconds after (longer than an agent's pause
  between steps); then it is hidden: no painting, no
  `requestAnimationFrame`, `document.visibilityState` is `hidden` and its
  timers are throttled. Any command or viewer shows it again before it runs.
  Eleven busy sites idle in `suitecut-session` dropped from 340–550% CPU to
  about 30% on an M4. Embedders turn it on with the new
  `LaunchOptions::hide_background_pages`; without it every page keeps drawing
  as before. Focus emulation is off while a page is hidden, because Chromium
  keeps a page with emulated focus visible. Two new CEF suite cases check it
  in a launched engine. `cpp.hidden-pages` covers tab switches (the first
  frame is current, never the picture from before the page hid), captures,
  the agent's tools, navigation, reload, close, restart and dialogs on hidden
  pages. `cpp.hidden-media` covers media, recording and two sinks on one
  page. Tabs playing sound hide too, and their sound plays aloud: in a
  shared session the engine takes a page's sound (CEF's capture, which mutes
  the page and keeps it drawn) only for a recording or stream that asks for
  it, and plays what it takes. Such a recording gets sound that starts after
  it, not a sound already playing when it started.

- A recording started on a page that has stopped painting no longer waits
  forever for its first frame. The engine asked such a page for one
  snapshot, which on a quiet page can bring no picture; it now asks again
  every 100 ms until the recording has its first frame. A recording without
  sound on a static page that had been idle for 3 seconds hung in 5 of 9
  tries before and in none of 16 after.

- Agent observations are an outline by default. `observe` in the CLI and MCP
  (`format: "outline"` elsewhere) returns the page as indented text in reading
  order, one line per control, heading, landmark and piece of text, such as
  `- link "Issues (40)" [ref=e35]`, instead of the compact format's JSON tables.
  On the benchmark's pages it is two to five times smaller and also carries the
  page's paragraphs; `interactive` leaves text out (four to six times smaller),
  `query` keeps matching lines with their containers and `urls` adds link
  targets. MCP sends the outline as a text block of its own and the CLI prints
  it after the reply with `--text`. The compact format, its deltas and the full
  tree are unchanged and one option away; the session protocol still defaults
  to compact. See
  [the client README](native/client/README.md#simple-agent-tools).
- Refs are stable. A ref names the same element in every observation until
  that element leaves the page, on SuiteCut's engine and on installed Chrome
  and Firefox, so the refs an agent holds stay good. A page that re-renders
  builds new elements for the same controls: an element that takes the place
  of one that left (the same role and name inside the same author-named
  containers, with no lookalike there, in the same document) takes over its
  ref. When a ref's element is gone at the moment of an action, which the
  browser reports before sending any input, `act` reads the page again and,
  if the ref was taken over, acts on that element once and marks the result
  `relocated:true`; otherwise it fails and the agent chooses again. The
  engine reports such an element after 250 ms out of the page instead of
  1000 ms, so the whole takes about a third of a second.
- Actions report what changed. `act` and `wait` default to
  `response: "changes"` in the CLI and MCP, and `observe` takes `delta: true`:
  the reply holds only the outline lines that are new (`+`) or gone (`-`),
  under the unchanged lines they sit inside, or the whole outline with
  `reset: true` after a navigation; `previousUrl` says when the address
  changed. Opening GitHub's branch picker reads as about 650 tokens instead
  of the page's 7,300. Before reading, `act` lets the page take the input in
  (a parsed document, no navigation under way, 80 ms without changes), so a
  click answered a moment later is not read as no change; `response: "none"`
  skips the wait and the outline. A failed action no longer lists
  alternative controls as JSON beside an outline.
- Observations hold up on busy pages. `observe` reads again, within its
  deadline, when the engine refuses a read because the document or one of its
  frames is loading or being replaced. A child frame that does not answer gets
  two seconds of a snapshot at most, where it got a third of the time left:
  on BBC News one advertisement frame stalled a snapshot for ten seconds of a
  thirty-second deadline, and the slowest of 90 snapshots now takes 2.3 s.
- Agent sessions cost less CPU. The engine keeps every response body readable
  after the fact through a second network agent, so each response was parsed
  and re-encoded twice on the browser's main thread. The engine now takes
  `--suitecut-private-bodies=off` (`LaunchOptions::response_bodies`), and the
  control program starts without it when its tools are fixed and cannot read
  bodies (MCP, JSON lines with `--tools`, `--simple`, unless they select
  `network`, `devtools` or `all`); `--response-bodies` and `--no-response-bodies`
  say so explicitly. Over the benchmark's pages and tasks this takes about 2
  to 3.5 s off the browser's main thread. `--fps N` sets the engine's frame
  rate.
- Agent sessions no longer grow with every request. The engine sent the
  client eight events for each request and kept each one, and the client
  queued them until a host polled; a host whose tools cannot poll (MCP, JSON
  lines with `--tools`, `--simple`, unless they select `network`, `debug`,
  `devtools` or `all`) never did. The engine now takes `--suitecut-network-events=off`
  (`LaunchOptions::events`), and the control program starts those hosts with
  it: the engine neither sends nor keeps request and response events, the
  client holds none, and a wait for a request fails saying why; `--events`
  and `--no-events` say so explicitly. Routes, interception and downloads are
  unchanged. Over 300 rounds of [the leak soak](benchmarks/README.md#leak-soak)
  (load, observe, screenshot, click, open and close two pages) the session
  grew by 4.9 MB a round before and 0.23 MB after, the control program's own
  memory stays flat where it reached 277 MB, and a round costs 7% less CPU.
  Hosts that read events keep them all, as before.
- Sessions that keep response bodies (named CLI and JSON lines sessions) load
  pages that make many requests faster; sessions without them, such as MCP and
  `--simple`, are unchanged. With response bodies kept, the engine looked
  through every request of the last 30 seconds on each network event to drop
  the expired ones, so the work grew with the square of the request count; it
  now drops them from the front of a deadline queue. Image
  body streams do the same on each tick and each new image. The engine also no
  longer writes each DevTools event's parameters back to text and parses them
  again before handling it, skips events it does not handle at all, and writes
  a network event as text for waiters only while one is waiting. On a local
  page of 350 requests loaded 20 times, the browser's main thread went from
  about 11.3 s to 8.6 s and the loads from 12.3 s to 9.4 s; a session with
  bodies kept now costs about what one without them does.
- Code mode. An agent can drive the browser by writing JavaScript that calls
  the tools (`await browser.act({...})`, with its own loops, conditions and
  variables) and get back only what the script returns, as
  `{ok, result, logs, calls}`. `suitecut-native-control --code` (with `--mcp`
  or JSON lines) publishes one tool, `code`, whose description carries the
  selected groups' tools as a TypeScript API; a named session has a `code`
  command, and `api [GROUP]` prints the declarations. Scripts run in the
  browser's own JavaScript engine, in an empty page of a context of its own:
  not in the website, not among the agent's pages, and with nothing embedded
  in the SDK. A failed tool call throws in the script; a run past `timeoutMs`
  is stopped, a stuck script included. In C++: `CodeRunner`, `code_tool` and
  `code_api` in `suitecut/code_mode.hpp`. The session service has it as the
  tool `code` of `agent.call`, over the tools a caller's grant allows; a
  script stops at its next call once a person takes the tab, and
  `--code off` leaves it out. Checked on SuiteCut's engine and on Google
  Chrome; not run on Firefox. See
  [the client README](native/client/README.md#code-mode).
- The `recording` agent tool records on SuiteCut's own engine. Its fields were
  external Chromium's, which the engine refused, so an agent could only record
  an engine page through the raw `command` tool or `suitecut-native-record`.
  The tool now takes one set of fields on both: `path` and `fps`, and on the
  engine `width`, `height`, `audio` (the page's sound) and `maxFileBytes`,
  with `pause` and `resume`; it keeps the engine's recording ID, so `stop`
  needs no argument. A field the browser in use does not take is refused by
  name. `suitecut-native-control` and `suitecut-session` use the FFmpeg and
  ffprobe a full runtime bundles beside them, or `--ffmpeg`/`--ffprobe`
  (`AgentDriver::set_media_tools` in C++). See
  [the client README](native/client/README.md#credentials-image-comparison-and-capture-artifacts).
- Saved profiles and cookie import in the session. A context the engine
  creates with `profile` keeps its cookies and site data in a folder of its
  own under the persistent profile (`SuiteCut-<name>`), across
  launches. A session `hello` binds an owner's tabs to the default profile,
  a saved one or incognito (an off-the-record context that goes with the
  owner's last incognito tab); popups keep their opener's. A host can
  `cookies.import` cookies into the default or a saved profile, and only the
  cookies the engine refuses are lost. See
  [the session protocol](docs/embedding/api-design.md).

## 0.1.1 alpha (native) — 2026-11-24

Published as the GitHub pre-release
[`native-v0.1.1`](https://github.com/skyaara/suitecut/releases/tag/native-v0.1.1),
with the two SDK archives, the embed kit, the runtime and their `SHA256SUMS`.
Fixes the 0.1.0 known issues and makes the runtime archive publishable.
Built and checked from commit `70381b4`; see the
[release record](docs/releases/0.1.1-alpha.md). Not notarized yet: Gatekeeper
blocks a downloaded copy of the runtime's or the embed kit's app until it is.

- Agent snapshots
  ([#2](https://github.com/skyaara/suitecut/pull/2),
  [#3](https://github.com/skyaara/suitecut/pull/3),
  [#4](https://github.com/skyaara/suitecut/pull/4)): compact views leave out
  icons that only inherit a pointer cursor and label nameless controls; controls
  with event handlers stay, and typed values stay out of labels. Rich-text
  editors are flagged as editable, drafts inside them stay out of labels, and
  editors are told apart by placeholder. The Chromium and Firefox DOM driver
  mints `s<ticket>e<index>` refs with a fresh ticket for every snapshot.
- Keep the build machine's folders out of every binary. The engine, CEF's
  wrapper, static OpenSSL, FFmpeg and libvpx compiled in absolute source
  paths, install prefixes or configure lines, which named the build
  machine's home folder; the 0.1.0 archives still do. Source paths are now
  mapped to the repository, CEF and libyuv roots, the dependency builds use
  prefixes under `/var/empty` and fail if a library names its build folder,
  and the release gates search every packaged file for the home path.

- Open software `.webm` recordings at the first audio sample. With audio,
  the VP9/Opus path now waits up to 1 s (or the first-frame deadline) for
  CEF's first audio packet and starts the recording there, like `.mp4`
  already did, instead of padding about 140 ms of silence.
- Run `evaluate` in the new document when a navigation refused it. When
  Chromium reports that the script never ran ("Cannot find default execution
  context", "Cannot find context with specified id"), `evaluate` runs it
  again within the page's timeout. When the document was replaced while the
  script ran, it is not run again; the error now says it may have partly run.
  The batch `evaluate` step behaves the same way.
- The runtime's FFmpeg is now an LGPL-3.0-or-later build (FFmpeg 9.0.2 with
  libvpx 1.17.0, opus 1.6.1 and the kit's static OpenSSL), built for macOS 14
  by `scripts/build-runtime-ffmpeg-macos.py` from sources pinned in
  `native/browser/macos-ffmpeg.json`. It links only macOS's own libraries.
  H.264 goes through VideoToolbox (`h264_videotoolbox`) for recordings and
  streams on macOS; there is no x264 or x265.
- The runtime archive ships the complete corresponding FFmpeg source and its
  licences (`share/src/`, `share/doc/SuiteCutRuntime/media/`), and uses the
  official CEF engine (no proprietary codecs), so it is no longer held. Its
  manifest records `redistributionReady` and any `publicationHold`.
- Sign release archives with the hardened runtime and CEF's GPU and renderer
  helper entitlements, ready for notarization. `--notarize PROFILE` on the
  runtime and embed-kit packagers submits to Apple's notary service with a
  `notarytool` keychain profile and staples each app.
- The runtime packager checks which CEF the engine was built against
  (`--cef official|codecs`, `--cef-sdk`), records it in the manifest and holds
  a codec engine from publication. It also checks the bundled FFmpeg against
  its build record before re-signing it, which certificate-signed packaging
  could not pass before.
- Retry `codesign` for about three minutes when Apple's timestamp service is
  unavailable, instead of failing the build.
- The MCP server reports the project version instead of a hard-coded 0.1.0.
- Test fixes: the control fuzz accepts a socket the worker already closed on
  macOS, and `network_body_transport_test` no longer misses its deadline
  under load (its fake engine wrote 2 MiB bodies one byte per system call).
- Fix the Linux engine build, which still included a header from the
  archived Node runner; the header now lives in `native/browser/work/`.
- Group the engine's flat source files into domain folders (`network/`,
  `media/`, `input/`, `dom/` and others; see `native/browser/ARCHITECTURE.md`),
  and format all native code with one `native/.clang-format`. No behaviour
  change.

## 0.1.0 alpha (native) — 2026-11-23

Published as the GitHub pre-release
[`native-v0.1.0`](https://github.com/skyaara/suitecut/releases/tag/native-v0.1.0),
with the two SDK archives, the embed kit and their `SHA256SUMS`.

The first native-only release of suitecut, an **alpha for macOS arm64 (Apple
Silicon)**. Interfaces can still change before 1.0. It has four archives:

| Archive | What it is | Needs | Public release |
| --- | --- | --- | --- |
| `SuiteCutClient-0.1.0-macos-arm64-shared` | C++20 SDK and C ABI as a shared library, with `suitecut-native-control` (the browser-control CLI and MCP server), the agent skill and CMake exports | macOS 14 | yes |
| `SuiteCutClient-0.1.0-macos-arm64-static` | The same as a static library | macOS 14; the program that links it supplies OpenSSL 3.5 or newer | yes |
| `suitecut-embed-kit-0.1.0-macos-arm64` | The signed embed kit: `suitecut-browser.app` (official CEF 156.0.30, no proprietary codecs) and `suitecut-session`, for showing and sharing a live page inside a macOS app | macOS 14 | yes |
| `SuiteCutRuntime-0.1.0-macos-arm64` | Everything in one folder: the SDK, the CLI with a `suitecut` launcher, the codec-enabled engine and FFmpeg for recording | macOS 15 | held |

The runtime archive is built and verified but held from public release: its
bundled FFmpeg is Homebrew's GPLv3 build (with x264 and x265), which may not be
redistributed without its complete corresponding source. Its engine is also the
third-party codec build of CEF, which carries no codec patent licence. The SDK
archives and the embed kit contain neither.

`SC_ABI_VERSION` and `SC_EMBED_ABI_VERSION` are both 1. Every binary is signed
with a Developer ID certificate.

Versioning restarts at 0.1.0 for the native line; 2.x was the Node.js package,
which now lives only on the `archive/node` branch. The version is set in one
place, the client's `project()` line in `native/client/CMakeLists.txt`, and the
engine bundle, `suitecut-session`, archives and `kit.json` read it from there.

Not in this release: Linux x64 and Windows builds are not qualified (Linux
builds from source but was not tested for 0.1.0; Windows runtime packaging
does not exist), and codec playback acceptance and folder upload have no
native checks yet (their old checks were Node only).

Known issues:

- A `.webm` recording with audio (software VP9/Opus) can open with about
  140 ms of silence: that path admits video before CEF's first audio packet,
  and the recorder pads the gap. `.mp4` recordings (VideoToolbox H.264/AAC)
  wait for the first audio packet and open within about 10 ms. Record to
  `.mp4` when the opening audio matters.
- Recording throughput depends on the encoder and on machine load. On the
  release build, `.mp4` passed 12 of 12 cases, up to 3840×2160 at 120 FPS with
  120 distinct FPS. `.webm` passed 10 of 12: the two audio cases fail on the
  opening silence above, and software VP9 kept 96 distinct FPS at 2560×1440
  and 44 at 3840×2160 when asked for 120. In one earlier full run a 2560×1440
  `.webm` recording failed with "Native encoder video pipe failed" under load
  and passed when run alone.
- Not notarized yet: a downloaded copy of the embed kit's or runtime's app is
  blocked by Gatekeeper until it is.

- Fix `get url`, `get title` and `read` failing right after an input that
  navigates. They ran in the document being replaced and failed with "Cannot
  find context with specified id"; they now read again in the new document
  within the page's timeout. These reads have no side effects; `evaluate` is
  unchanged. A benchmark run that stopped for 90 s on this error was reading
  replies wrongly: the CLI prints JSON keys sorted, so a failed reply starts
  `{"error":`, not `{"ok":`.
- Read the engine bundle's and the packagers' version from the client project
  instead of `package.json`, which no longer has one.
- Build macOS archives that run on macOS 14 and 15, not only on the build
  host's macOS. The engine, the CLI and the SDKs link the static OpenSSL, curl,
  libpsl and Brotli the embed kit builds for macOS 14 instead of bundling
  Homebrew's dylibs, which need the host's macOS (27). The packager's new
  `--require-macos` fails when any file needs a newer macOS, its manifest
  records the real minimum, and `--system-library` links FFmpeg to macOS's own
  liblzma. The shared SDK's CMake package no longer asks its consumers for
  OpenSSL.
- Fix undefined behaviour in the C ABI when a C caller passes an out-of-range
  enum value (`sc_view_edit`, `sc_tab_history`, pointer events, session role,
  sink kind, remote backend): the value is now read as an integer before it is
  range-checked.

### Changes since 2.0.0

These landed on the development line between 2.0.0 and the move to native.
Entries that name Node.js APIs (`ariaSnapshot()`, `locator.*`,
`createBrowserViewer`, the Kokoro narration and the npm packages) describe code
that is now only on `archive/node`; the engine and C++ work they describe ships
in 0.1.0.

- suitecut is native only. The Node.js product is removed from this line and
  kept on the `archive/node` branch, which is not developed further: the
  `suitecut` npm package (recording, narration, Kokoro voices, rendering, CLI and
  Node APIs), `@suitecut/browser-control`, `@suitecut/shared-browser`, the
  native test runner (`native/runner`, whose tests ran in Node), its proof
  supervisor (`native/tools`), the vitest suite, the Node examples and the
  Node-driven verification scripts. What remains is the CEF engine, the C++
  client SDK and C ABI, the `suitecut-native-control` CLI and MCP server, and
  the macOS embed kit. The CEF regression suite (`tests/cef`) now runs only its
  five C++ workflows and needs no Node. Node.js is still used as a tool to build
  the website and run the benchmark harness.
- Merge the macOS embed kit and Napdock's shared browser session: a signed
  macOS 14 kit folder with the engine and the `suitecut-session` service,
  IOSurface view sharing, person-answered permission, HTTP auth and file
  prompts, and download waits.
- Pin CEF 156.0.30 (Chromium 156.0.8078.96, stable) instead of the 156.0.7
  beta. Linux x64 uses CEF's official minimal archive. macOS arm64 uses
  OpenArch's third-party build of the same tag with proprietary codecs, so
  H.264, AAC and HEVC play there; it is not an official CEF build and carries
  no codec patent licence. macOS arm64 is now the platform where codec playback
  is verified, since the codec build can't be produced on Linux here. The
  experimental `cef-patches` still target the 156.0.7 sources.
- Remove every size, count, byte, depth, length, concurrency and retention
  limit suitecut imposed itself, including the ones that copied a Chromium
  number. Chromium, CEF, V8 and FFmpeg enforce their own limits and errors.
  Timeouts, wire and file formats, overflow guards and validity checks stay;
  `native/browser/LIMITS.md` lists them. Nothing is clipped, dropped or evicted
  for size any more: journals and media queues are released with their page or
  context, so a long-lived busy page holds more memory than before. This changes
  public behaviour:
  - `Network.enable` asks for 2,147,483,647 bytes for `maxTotalBufferSize`,
    `maxResourceBufferSize` and `maxPostDataSize`, instead of Chromium's
    defaults.
  - `route.fetch()` and native API requests follow any number of redirects by
    default (`maxRedirects` defaults to 2,147,483,647); a `maxRedirects` you
    pass still applies.
  - `NativeBrowserViewerState` no longer has `maxWidth` and `maxHeight`, and
    the viewer and recordings no longer fit or clamp to 3840×2160. Launch
    `deviceScaleFactor` takes any positive number, frame rates have no 120 FPS
    maximum, and the viewer and native publishing no longer stop at eight
    clients and four publishers.
  - `native/client` option limits default to 0, meaning no limit; a value you
    set is still enforced. The `CredentialVault::max_*` constants are deleted.
    The simple agent's `act` takes any number of actions, and `observe`
    returns every control unless `maxControls` or `maxTextBytes` is set (they
    were 64, 100 and 8 KiB).
  - The native runner no longer caps attachments, steps, hooks, soft errors,
    output paths, stdout streams, file writers, retries, shards, projects,
    workers, fixtures or JSON depth, and their budget-receipt fields are gone.
    Timeouts stay, including the 120,000 ms `amendTimeout` ceiling.

- Let a tab that a link or `window.open()` opens take commands as soon as its
  page commits. It used to wait for the page's load event, so on a site with
  slow images every snapshot, click and `page.url()` on the new tab waited
  too, and `page.url()` read `about:blank` meanwhile. A Coursera course page
  opened from search took 20 to 30 s before its first snapshot.
- Add `ariaSnapshot({ mode: 'ai', interactive: true })`, a snapshot of only
  what an agent can act on: links, buttons, fields and other controls, with
  the headings and named landmarks around them, and no text or URLs. Refs are
  the same as in the full AI snapshot, so `page.getByRef()` takes either.
  Hacker News is 8,500 characters instead of 37,800, about 40% smaller than
  agent-browser's `snapshot -i` of the same page.
- Make `ariaSnapshot()` about twice as fast on pages without a file input.
  Every snapshot used to walk the page twice, the first time only to find
  `<input type="file">` elements; a short DOM walk now answers that first,
  without sending the 70 KB snapshot script. On the five benchmark pages the
  median snapshot went from 287 to 140 ms.
- Send the query engine, the snapshot walker and the snapshot formatters to
  each document once instead of with every call. Every locator action and
  snapshot used to carry 60 to 150 KB of script, which the page compiled
  again each time. They now live in suitecut's isolated world, where page
  script cannot reach or change them; calls in the page's own world still carry
  the source, so a page never sees a new global. Snapshots are about a fifth
  faster and locator checks two to three times as fast.
- Take a snapshot in seven round trips to the page instead of nine: the check
  for file inputs runs inside the snapshot call, and the elements are read
  with the scope count. A page that is still busy after a navigation answers
  each round trip late, so this matters most right after a click.
- Hand Runtime, DOM, Accessibility and screenshot replies to their callbacks as
  Chromium sent them. Each used to be parsed, written back to JSON and parsed
  again on the browser's main thread; a snapshot now costs the browser process
  about 15 ms of CPU instead of 36 ms.
- Read a pseudo-element's `content` before its `display` and `visibility`
  when computing accessible names. Most `::before` and `::after` have no
  content, and each further read of their style costs a style lookup. AI
  snapshots took 50 ms instead of 85 ms on Wikipedia, 53 ms instead of 63 ms on
  GitHub and 32 ms instead of 42 ms on BBC News, and role locators with a name
  gain the same way. Names are unchanged.
- Format interactive AI snapshots (`ariaSnapshot({ mode: 'ai', interactive:
  true })`) inside the browser, so only the finished text reaches Node instead
  of the whole element tree, which Node used to check and format. The text is
  unchanged. Node uses about half the CPU per snapshot on Wikipedia (5.6 ms
  instead of 11.7 ms), and snapshots were 8 to 14% faster on five of seven
  benchmark pages and about the same on BBC News and react.dev. An older
  browser build still sends the tree, which Node formats as before.
- Make viewport screenshots about 2.5 times as fast, with the same pixels.
  Fonts and two animation frames are awaited only when animations are
  disabled or a style is injected, since Chromium renders a fresh frame for
  every capture anyway. The caret is hidden only when an editable element has
  focus, the steps that prepare frames run in parallel, the whole viewport is
  captured without a clip, and PNGs are encoded with Chromium's fast setting.
  On the five benchmark pages the median screenshot went from 221 to 80 ms.
- Normalize a locator's query plan once instead of on every retry of an
  action, which sent about 60 KB of script each time.
- Fix `node.getRootNode is not a function` when acting on a ref or handle
  whose `<a>` or `<area>` had been removed from the page. The walk up from an
  element took a removed link's URL host for a shadow host. GitHub's sidebar
  hit this after every soft navigation. The CDP and BiDi clients had the same
  walk and are fixed too.
- Retry a locator action whose element leaves the page between being found
  and being acted on, as Playwright does, instead of failing with "Element is
  not attached to the DOM". A snapshot ref still fails within about a second,
  with the hint to take a new snapshot, and an element handle fails at once.
- Fail a click, fill or other action on a snapshot ref within about a second
  once its element has left the page, instead of waiting out the whole
  timeout. The error says to take a new snapshot. An element that a re-render
  moves and puts back within that second is still acted on. On BBC News,
  whose navigation re-renders after load, a stale ref used to cost the full
  action timeout.
- Measure a request's retained metadata without serializing its body, which
  cost about 5 ms per MiB of `postData` on every request event.
- Take network bodies of any size, as Playwright does. Up to 192 MiB each, the
  largest response Chromium's DevTools returns, now works for:
  - `route.fulfill({ body })` and `route.fulfill({ path })`
  - `route.continue({ postData })`, and a route handler reading a large upload
  - `route.fetch()` with a large `postData` or response
  - `request.postData()` and `response.body()`
  - `recordHar` and `routeFromHAR` bodies, and HAR archives up to 1 GiB per page
  - `APIRequestContext` uploads and responses, multipart forms and streams
  These used to fail past 2 MiB per body (8 MiB per page for route uploads,
  16 MiB for request bodies in flight), mostly as "Failed to fetch". Bodies
  also travel in 8 MiB chunks instead of 24 KiB ones, so a 16 MiB
  `response.body()` takes about 1 s instead of several. A request whose
  metadata outgrows what suitecut keeps no longer closes the browser. A message
  sent through `routeWebSocket()` still stops at 2 MiB, which suitecut's
  Chromium patch holds, and the error now says so.
- Stop a screenshot from waiting forever on a page whose iframes keep
  reloading. On BBC News, `page.screenshot()` waited out its 30 s timeout
  "waiting for fonts to load" in about one run in three. iframes are now
  prepared as Playwright prepares them: one without a document yet, one that
  navigates away and one that throws are captured as they are, and fonts are
  awaited in the main document only.
- Add `benchmarks/`: one command, `node benchmarks/run.mjs`, that measures
  suitecut, agent-browser and browser-use on the same seven public pages and
  eleven read-only tasks, five of them across several pages (launch, snapshot
  speed and tokens, screenshot speed, whether each task reaches its goal, why
  any step needed a retry, and the CPU time and peak memory of every process
  each run starts). Every script and every raw result
  is in the repository.
- Make AI snapshots faster and smaller. A 25,000-element page takes 3-5 s
  instead of 17.6 s, 100,000 elements finish instead of timing out, and a
  default `ariaSnapshot()` of 100,000 elements takes 6-10 s instead of 75 s.
  Names were computed with a whole-document `<label>` walk per element, styles
  were read again for every check, and the reference forest was parsed three
  times. AI snapshots also use fewer tokens: refs are short (`s1e5` instead of
  `r` plus 32 hex digits), a name that only repeats its children's text is left
  out (rows, cells, card links), and same-origin links are written as paths.
  Hacker News is 18% smaller, BBC News 26%, Wikipedia and GitHub 6%. Default
  and `toMatchAriaSnapshot()` output are unchanged. Refs from earlier versions
  no longer resolve.
- Snapshot pages of any size and depth. The 8 MiB YAML, 16 MiB JSON and
  1,000,000-node caps are gone, the `depth` option is no longer capped at 64,
  and an AI snapshot covers up to 1,000 iframes, Blink's own per-page limit,
  where it used to fail past 31.
- Stop an AI snapshot from waiting on an iframe the page has removed. BBC News
  removes one after load, and about one snapshot in three waited a third of
  its timeout (20 s) for it; it now shows that iframe empty, as Playwright does.
- Take inputs of any size, as Playwright does. A command to the browser used
  to stop at 64 KiB, so `page.evaluate()` arguments, `setContent()` HTML,
  `fill()` and `insertText()` text, `getByText()` strings, ARIA templates and
  `addInitScript()` sources larger than that failed. All of them now pass
  16 MiB. Init scripts stop only at 64 MiB per context, so their JSON fits
  Chromium's 128 MiB IPC message, and the error names that limit. Large
  commands sent from inside a DevTools callback no longer fail with "Could not
  dispatch DevTools command", which also lets a default `ariaSnapshot()` of a
  100,000-element page finish.
- Keep a page open when a busy renderer takes more than 30 s to confirm a new
  frame's init scripts. The page used to be closed; the frame still runs its
  scripts, and `diagnostics` counts it as `initScriptLateAcks`.
- Add `locator.click({ fallback: 'js' })`, an opt-in suitecut extension for
  agents. When the element stays covered, off-screen, hidden or moving for
  `fallbackAfter` ms (default 1000), the click stops waiting and runs
  `element.click()` instead, as browser-use does. Disabled elements, refs
  whose element is gone and every other timeout still fail as usual, and a
  click that may already have reached the page is never sent again. Without
  the option `click()` behaves as in Playwright.
- Say why a click, hover or fill timed out. On real sites most of suitecut's
  10 s click timeouts ended with only "waiting for element actionability" or a
  bare "Native operation timed out", so an agent could not tell a covered link
  from a disabled button or a stale ref. Like Playwright's call log, the
  timeout now names what it waited for: the element to be attached, visible,
  enabled, inside the viewport or editable, or the element that intercepts
  pointer events, such as the Guardian's consent `<iframe>` or Goodreads'
  `<div class="themeBgImage">`. A ref whose element a carousel or re-render
  removed says so and asks for a new snapshot. A deadline noticed partway
  through resolving a ref keeps the same call log. The click still waits and
  lands once the cover goes away, as in Playwright. A ref snapshot through the
  DOM driver also takes up to 1,000,000 refs, up from 65,536.
- Stop suitecut's own bookkeeping from closing pages that Chrome loads fine.
  In a 1,200-action soak across busy real sites, Chrome rendered every page.
  Every page or browser death came from one of suitecut's internal checks
  escalating a timing or size anomaly. Now:
  - An internal error on one page closes only that page, with its reason. It
    used to end the browser and every other page.
  - Cancelled work stays tracked until Chromium answers. If Chromium hasn't
    answered 30 s after cancellation, the work gives back its slot and is
    counted in the page's native `degraded` diagnostics, as an unanswered CDP
    call is in Playwright. This covers selector waits, element state, handle
    disposal, owner frames, snapshot references, page errors,
    authentication, and WebSocket and body output. On IKEA and
    OpenStreetMap, this check closed the page 30 s after a slow wheel.
  - A second debugger pause without `Debugger.resumed` supersedes the first.
    Chromium sends no resume when a navigation replaces the paused document,
    which closed Allrecipes pages after a click led to a sign-in page.
  - Chromium's "Session with given id not found" reply for an iframe or
    worker that has gone now retires that session. Before, it ended the
    browser.
  - Content a site controls is clipped or dropped instead of failing:
    - WebSocket frames over 16 MiB keep their first 16 MiB and are marked
      `truncated`.
    - Console messages over 8 MiB and source URLs over 8 KiB are clipped.
    - Exceptions over 24 MiB and bursts of page errors are dropped.
    - Requests past 8,192 open ones push out the oldest.
    - Too many sockets or auth challenges are no longer tracked; a challenge
      that can't be tracked is answered with CancelAuth.
    - At 4,096 requests, the request table evicts its oldest request even if
      it is unfinished (long polls, streams), and a network event over 1 MiB
      is dropped.
    - A HAR recording that reaches 2,048 entries stops growing instead of
      ending the browser; worker and context journals drop a record they
      can't hold.
    - A frame suitecut can't track is left to Chromium.
    - A widget mouse lease whose document navigated away is dropped, and
      the next input takes a new one.
    - Request and response header bookkeeping forgets its oldest request
      when full, and that request reports its headers as unavailable.
    - A request whose inline POST body doesn't fit is published without it.
    - A frame created past the init-script tracking limit still gets its
      scripts.
    - Page errors past 64 in flight are still reported, in order, from
      their description.
    - A Debugger command Chromium leaves unanswered, including suitecut's
      clean-world dispatch, resets that Debugger session instead of closing
      the page.
    - HAR recordings hold 16,384 entries and 64 MiB of metadata, up from
      2,048 and 16 MiB, and stop growing past either instead of failing.
    - Trace aria snapshots can be 8 MiB, up from 64 KiB, so busy pages keep
      them. A snapshot that can't be taken is skipped instead of failing the
      whole trace.
  - Deliver what Chrome and Playwright deliver instead of clipping it at
    suitecut's own limits. The limits left only bound memory;
    `native/browser/LIMITS.md` lists each one still to raise and how a page
    reaches it.
    - WebSocket frames up to 16 MiB arrive whole, up from 2 MiB, and so do
      `waitForEvent` predicates on them. A frame over 2 MiB used to end the
      browser, because the host rejected its `truncated` marker.
    - Console messages up to 8 MiB and page errors up to 24 MiB arrive whole,
      up from 1 MB and 1 MiB. A page error's description splits into `name`
      and `message` as in Playwright.
    - `request.postData()` returns bodies up to 64 MiB, up from 2 MiB. HAR
      recordings keep request and response bodies up to 64 MiB, and 512 MiB
      of them in all, up from 2 MiB and 16 MiB.
    - HAR files hold 65,535 entries and 256 MiB, and trace archives 65,535
      entries and 1 GiB, up from 4,096 entries and 32 MiB and 128 MiB.
    - Event predicates, as in `waitForResponse(fn)`, read from a journal of
      65,536 page events, up from 128. On a busy page they failed with
      "event journal cursor expired" while the host checked one response.
    - A request body the host has no room for reads as unavailable instead of
      ending the browser.
    - A page whose main thread stays busy past 30 s, as IKEA product pages
      do, stays open. A slow DevTools reply used to close it, and the soak's
      reload could not bring it back, so every later step failed. Calls made
      while the page is busy time out as they would in Chrome, and a
      `response.body()` that timed out can be read again once it answers.
    - A document whose init script bootstrap fails, usually because a click
      navigated away while it started, no longer closes the page. It is
      reported as a console error and in diagnostics, as a child frame's
      already was. lobste.rs closed the soak's page this way.
    - Locators and `ariaSnapshot()` work on pages of up to 1,000,000
      elements nested up to 512 levels, up from 100,000 elements for every
      CSS query and 65,536 nodes and 64 levels for snapshots. The full Python
      docs index, 44,000 elements, used to fail every snapshot. An accessible
      name over 64 KiB is cut there instead of failing the snapshot.
    - `tests/cef` `resilience.*` cases reproduce each of these volumes
      locally, and `pnpm soak:real-sites` replays the real-site soak that
      found them.
- Stop an unwatched live viewer from slowing the browser down. A viewer
  subscribed to every frame for as long as it was open, so on an animated page
  the browser copied each paint and the host read it even with nobody
  watching: on GitHub this took about half a core of Node and made commands
  six times slower. The viewer now listens only while a client asks for
  frames, and stops 5 s after the last request.
- Keep the browser running on ad-heavy sites such as Allrecipes. Requests of
  an iframe whose target went away never finished, so they filled the
  page's 1,024-row response table and the whole browser closed with "Native
  document response limit exceeded". Those requests now end with the target,
  and a full table drops its oldest row instead.
- Leave content hidden by `content-visibility: hidden`, such as
  `hidden="until-found"` and Wikipedia's collapsed navigation boxes, out of AI
  snapshots and `getByRole`, as Playwright does. Agents picked those links
  from the snapshot and every click waited out its timeout.
- Stop closing pages that contain a sandboxed iframe. Chrome runs a sandboxed
  frame in its own process, refuses `Debugger.enable` there because script is
  prohibited, and suitecut treated that refusal as a broken channel. A page
  with `<iframe sandbox srcdoc=…>` closed with "Debugger script-cache policy
  failed". Now that frame just has no debugger.
- Keep AI snapshots working on pages full of ad iframes. A snapshot read every
  iframe and failed whole if any child navigated, detached, errored, never got
  a document (a request that never answers, a lazy frame) or sat busy, so on
  BBC and CNN every `ariaSnapshot({ mode: 'ai' })` timed out for minutes. As in
  Playwright, such a child now leaves its iframe line empty. A child that
  doesn't answer gets a third of the time left (at least 1 s) before the rest
  of the page is captured without it.
- Capture an AI snapshot again, within the same timeout, when a navigation
  replaces the page's document mid-capture, and don't close the page when a
  paused init snapshot for a child or already-replaced document can't be
  delivered.
- Raise AI snapshot bounds from 4,096 nodes and 64 KiB to 65,536 nodes and
  16 MiB (8 MiB of YAML), and the DOM query work budget twentyfold, so long
  pages such as GitHub file views, Hacker News threads and python.org's
  changelog snapshot instead of failing with capacity or work-limit errors.
- Snapshot pages built from nested framesets, such as Craigslist's forums.
  The page's body was found with a selector that matched every nested
  `<frameset>`, so strict resolution failed.
- Stop the browser freezing on sites that use WebAuthn, such as npr.org. On
  macOS 26.2 and later Chromium asked the system whether iCloud Keychain holds
  passkeys with a synchronous call on the browser's UI thread, and when the
  passkey agent was slow every command timed out. suitecut's bundle can't use
  iCloud Keychain passkeys, so the check is off.
- Keep the browser running when an iframe can't get its isolated world or
  frame tree. On CNN an ad frame that went away mid-call ended the whole
  browser with "Native DOM execution world could not be created". Now that
  frame is skipped, as in Playwright, and the next operation that needs its
  world asks again.
- Let a person take control after an agent browsed sites full of ad iframes.
  DevTools commands sent to an iframe whose target then detached are never
  answered, and they counted as work in flight forever: after eBay, 490 of
  them blocked every later handover in that browser. They now end when the
  target detaches, on page and worker channels alike. Best Buy also starts
  shared workers from `blob:` URLs that never run, and Chrome never answers
  their startup commands; a handover no longer waits on a worker's own
  startup. A snapshot held by an earlier document in the back/forward cache no
  longer blocks a handover either.
- Say what is still running when **Take control** can't transfer: the error
  now ends with "(waiting on …)", naming the native work the handover waits
  for, down to the source line that posted a pending native task.
- Stop long sessions on busy sites from saturating the Node host. Once a
  browser had seen 4,096 requests, each new one re-serialised the metadata of
  every retained request to measure the cache, so on CNN the host spent most of
  its CPU on bookkeeping. Every browser reply then waited, snapshots and
  commands timed out, and handovers failed. Retained requests now reuse the
  size measured when they were last observed.
- Keep a page open when the browser is too slow to answer a live-frame
  subscription. A timeout ended the whole browser with "Native frame
  subscription failed"; the subscription is now asked for again.
- Keep **Take control** and **Resume AI** waiting while a heavy page keeps the
  browser busy. On CNN and BBC the browser's UI thread could take more than
  two seconds to answer the handover's idle check, so the takeover failed with
  "Native browser command timed out", and a failed release left the agent
  waiting for a person who had already let go. A slow answer now counts as
  busy, and the handover keeps asking until its own deadline.
- Allow a 64 MiB / 65,536-event output backlog to the host. A video page on
  BBC produced an event burst while the host was busy and the browser exited
  with "Native event stream exceeded its bounded output budget".
- Keep pages open when a frame fails to start, and keep the browser running
  when its first page crashes. A child frame that couldn't bootstrap its init
  scripts, usually an ad frame removed while it loaded, closed the whole page
  with "Native browser: Uncaught". Now only that frame is affected, as in
  Playwright. A crash of the first page no longer ends the browser: the page
  emits `crash` and `page.reload()` recovers it, like any other page.
- Let a person take over and hand back a crashed page in the live viewer. The
  viewer shows that the page crashed, its ↻ button recovers it, and frames
  resume after recovery, whoever reloads the page. Before, takeover and Resume
  AI could wait forever: a crash left the page's earlier init-script snapshots
  and in-flight DevTools commands looking busy, and kept held keys and buttons
  counted as pressed.
- Let a recovered page stream again on macOS. Live streams were marked failed
  on a crash but only re-enabled on recovery on Linux.
- Stop closing busy pages with "Native network metadata publication capacity
  exceeded". Each network event waited for the host to acknowledge the POST
  body before it, and on eBay an ad beacon's body went unacknowledged while
  the viewer streamed frames, so 256 events piled up behind it. Bodies and
  events share one ordered pipe, so an event now goes out as soon as its body's
  chunks are queued, and the chunks go out at once instead of on the next
  10 ms tick. As in Playwright, a POST body that still can't keep up costs
  that request its body (`postDataUnavailable`), not the page, and a body the
  host never confirms consuming no longer closes the page after 30 s.
- Retry `fill`, `check`, `selectOption`, `scrollIntoViewIfNeeded` and other
  form actions when a navigation replaces the element's document mid-action,
  as Playwright does, instead of failing with "Native form evaluation failed".
- Let a person take control from the live viewer on busy sites. The handover
  waits for native work to finish, but on a page like eBay each request kept a
  short-lived correlation in case an auth challenge arrived, and console
  messages kept their arguments, so **Take control** always failed with "could
  not transfer while native work is active". Both now count as resident state
  during a handover; challenges in flight and argument reads still wait.
- Add `network: true` to `createBrowserViewer` and `--network` to `view`: the
  viewer also listens on this machine's network addresses, so a phone, tablet
  or another computer on the same network can watch and take over. It is plain
  HTTP with the link's bearer token; loopback stays the default.
- Keep `locator.waitFor()` and other expectations waiting when a navigation
  replaces the document they were polling, as Playwright does, instead of
  failing with "Cannot find context with specified id".
- Truncate frame names longer than 1024 UTF-16 units instead of closing the
  page with "Native frame name metadata encoding or unit limit exceeded". Ad
  frames on eBay and Target carry kilobytes of JSON in their names.
- Remove the shared browser recording's `area` option. `'window'` recorded a
  dark band where the toolbar is, because the tab strip and toolbar are drawn
  on a separate surface.
- Add shopping-site examples: a narrated eBay tour (`examples/real-sites/ebay.ts`),
  Apple's iPhone store rendered at 24, 60 and 120 fps
  (`examples/engine/frame-rates.ts`), a headless eBay run with `recordVideo`
  and a phone taking over an agent through the live viewer
  (`examples/browser-control`), and an MCP host driving the shared browser
  through eBay while it records itself (`examples/shared-browser/agent.ts`).
- Record the shared browser's window with `browser.startRecording({ path, fps })`.
  Chromium hands each composited frame to the browser process (the shared browser
  now disables `RemoteCoreAnimationAPI`), where a hook on the window's layer
  crops it to the page and copies it on the GPU, and only at the requested rate.
  It is then encoded through the existing media pipeline. Pages see no
  difference. `MacCapturePool` takes a larger budget for 2x frames.
  `audio: true` adds the front tab's sound; capture is on only while such a
  recording runs, and the captured sound is played back so the page stays
  audible. The MCP server adds `browser_record_start` and `browser_record_stop`.
- Add `@suitecut/shared-browser` 0.1.0 (preview): one native browser window with
  SuiteCut's own tabs that a person and an agent use together, with a TypeScript
  SDK and the `shared-browser-mcp` stdio MCP server. Input is trusted, CDP runs
  in-process, and permission prompts and dialogs wait for an answer.
- Prepare `suitecut` and `@suitecut/browser-control` 2.1.0, and add
  `pnpm release:check`, which checks every npm package's manifest, tarball and
  registry version without publishing.
- Keep Kokoro narration word timing when espeak joins several words into one
  phoneme run, instead of failing to map token durations to words.
- Say "suitecut" as "suite cut" in Kokoro narration; espeak read the one word as
  "sooty-cut". Captions keep the written name.
- Fix `suitecut.click()` on a link that navigates: the recording layer now waits
  for the new document's root element and the step retries once, instead of
  failing with "Cannot read properties of null" or "cursor is not installed".
- Add `examples/real-sites` (Wikipedia, MDN and Chrome Music Lab's Song Maker),
  recorded against the live sites; they replace the sample-shop demos on the home
  page (`scripts/record-site-demos.mjs`). Point the other examples and snippets at
  a live Wikipedia page instead of example.com.
- Replace the site's flow chart with hand-drawn diagrams and numbered
  explanations on the home page, About and the docs; colour each diagram node
  inside its own outline; add a Shared browser docs page; and return to the wide
  page layout.
- Move the site onto a new design system, add a page per package under `/packages` with a
  hand-drawn diagram, quick start and limits, and add an explainer film for each
  package that suitecut records, narrates and renders itself
  (`scripts/record-site-films.mjs`).
- Add a complete real Song Maker example with isolated SDK tarball installation,
  external packages, browser actions and verified 1080p60 recording with page audio.
- Preserve bounded inline resource URLs in network observations and retain
  underlying protocol validation errors for diagnostics.
- Retire late audio-capture errors on committed CEF page close while preserving
  active-stream failures and cancelable beforeunload behavior.
- Split the C++ SDK into private build modules with stable installed C/C++ APIs,
  relocatable static/shared packages, source archives and consumer checks.
- Split the CEF browser implementation into protocol, runtime, page and process
  modules with domain controllers and architecture checks.
- Add a strict local 90-case CEF regression package with bounded workers,
  source/runtime fingerprints and verified process cleanup; CI remains unchanged.
- Fix navigation-close shutdown draining, duplicate debugger completions on libc++,
  and frame metadata regression during out-of-process frame navigation.
- Add macOS ARM64 capture, VideoToolbox encoding, bounded media backpressure,
  timestamp/audio clock fixes, runtime packaging and reusable signing policy.
- Keep the native CEF recording and streaming APIs and their shared media pipeline.
- Accept integer capture/output FPS from 1 through 120 with timestamp-based hold/drop
  resampling and exact audio sample boundaries.
- Remove the legacy external browser backend, its dependencies, reporter/test
  integration, examples, generated demos and performance comparison tooling/data.
- Preserve native capture, media and lifecycle verification.

The pre-cleanup source is retained in the local checkpoint
`checkpoint/native-cef-120fps-before-playwright-benchmark-removal` at `bf9fa19`.
