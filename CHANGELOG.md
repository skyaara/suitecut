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

Agents:

- Wherever a ref goes, a control's role and name do too, as the outline prints
  them: `click 'button "Save"'`. `button "Open" in "EX-2"` is the one in the
  row, card, dialog or region that says EX-2, or under that heading. A name is
  looked up when its step comes, so one sequence or script can go on to pages
  and dialogs not read yet. The whole name goes before a part of one, and a
  name that fits several controls sends nothing: the error (`ambiguous`) lists
  each with its ref and where it is. When the name was only a part, the
  reply's `matched` says which control it was.
- Refs stay good after a look at one part of the page (`scope`) or at another
  tab. The engine and the agent each forgot the refs of the rest.
- A sequence goes on when a step opens a dialog and the next one is the
  `dialog` action that answers it.
- `check`, `select`, an upload and a drag of an element that left the page say
  `staleReference` at once, or follow the element that took its place, as a
  click did. They waited out their whole time. A box the page draws anew when
  it is clicked is no longer reported as not ticked.
- An empty list of files clears a file input, as documented: `upload` with no
  files, or `set_input_files({})`. It always failed. The page gets `input` and
  `change`, which Chromium does not mark as trusted.
- A `fill` or `select` whose time ran out while the engine was looking for the
  field says that nothing was sent. It was sometimes reported as uncertain.
- `wait` for a text finds it when the page has it in several elements side by
  side, as the outline prints it.
- A drag no longer starts beside its source on a page that scrolls: the target
  was scrolled to an edge or the middle although it was in view, which moved
  the source from under the pointer.
- Replies are shorter. Of the text 52 benchmark tasks read, a quarter said that
  things had gone as asked:
  - Over MCP, and in the CLI with `--text`, a reply holds only what did not go
    as asked and what the page did. A sequence lists only the steps with
    something to say. Without `--text`, and in the C++ and C APIs, nothing is
    left out.
  - `observe` over MCP, and the CLI's `snapshot`, return the whole page the first
    time, and then what changed since the agent last read it in that form, and `notShown` counts the lines left
    out. **Changed default:** `delta:false`, or `snapshot --full`, reads the
    whole page again. A search in between no longer makes the next reply whole,
    and what a code script reads does not count as read by its agent.
  - A `<select>` has its options on one line, without refs, and says what is
    `selected` itself. `type` and `editable` are left out where the role says
    as much. This changes the outline in every API.
  - A line break inside a JSON string is `\n`, not `\u000a`.
  - `help GROUP` prints the tools as TypeScript, half as long as their schemas,
    which `tools GROUP` still prints.
  - **Changed:** the CLI's `snapshot --full` is the whole page as an outline.
    What it was, the JSON tree with every property, is `snapshot --detail`.
- A script that calls a tool it does not have is told which one, whether another
  group has it, and the tools it can call.
- An open dialog no longer costs an agent's command its whole time limit. The
  engine ends every command that waits for the page as the dialog opens, and
  refuses new ones, with the code `dialogOpen`. The CLI and MCP turn this on; in
  the SDK it is `LaunchOptions::dialogs_end_commands`, off by default. A click
  that opens one answers in 0.1 seconds instead of 4.6, and a look, a wait or
  an answer that meets the next dialog names it instead of timing out.
- After an action or during a wait, the part of the page last looked at may be
  gone: a dialog that closed, a panel that was replaced. The whole page is read
  then; it used to be waited for until the time limit. An `observe` whose
  `scope` matches nothing says so.
- A grid's cell with a `tabindex` is a control with a ref, and a control whose
  name and text differ shows both.
- A `fill` that runs out of time while its own check of the field is running
  waits a moment for the answer, so it can say that nothing was sent.
- A sequence takes `get`, `read` and `tabs` steps, and so does `batch`.
- Options inside an `<optgroup>` are in observations, ARIA snapshots and role
  locators. A closed `<select>` draws no group, so each was taken for hidden
  with all it held, and an agent never saw those options.
- In code mode an `act`, `wait` or `observe` that answers `ok:false` throws in
  the script, as the documentation said every failed call does. A script used
  to go on as if the action had worked. The error has the answer's `code`, and
  the whole answer as `result`.
- `read` takes `as:"table"` and `as:"list"` and returns rows: tables and ARIA
  grids with their column names, and a page's repeated items whatever their
  markup. `scroll:true` reads all of a virtual or endless list in one call
  (3,000 rows in about 6 seconds), `find` stops at a row and leaves it in view, and
  `complete:false` says that rows may be missing. The CLI has
  `read table|list [REF] [scroll] [find TEXT | match TEXT]`.
- After an action `act` waits for the answers to the requests it started, up to
  two seconds, before it reads the page. The result lists the `requests` that
  changed something or failed (`POST /api/events 200`), those still `unsettled`,
  and whether a filled `field` kept its value, with the value it has now if not
  (only the length of a password, card number or code). A sequence is waited for
  in the same way; one that ended in a click on a link or in Enter used to be
  read before the page it led to.
- A pointer position left of or above a view is sent as it is, so that a drag
  out of the view keeps scrolling and selecting; it used to be moved to the edge.
- A tab whose host disconnects without detaching its view gets its own scale
  back, and the next host can attach to it without `replace`.
- With the SuiteCut engine a click on a link no longer waits for a navigation
  that does not come: that took 4.4 seconds for a download or an answer without
  a page, and 1.6 for a link that opens a tab or that the page handles itself.
  A page that is slow to answer is still waited for.
- `wait_for` works on the SuiteCut engine for text, a selector and a URL, as it
  did on Chrome. The engine did not know these waits and answered `Unknown
  native command`. The same holds for the C++ API's `wait_for`,
  `wait_for_selector`, `wait_for_text`, `wait_for_url`, and for `is_visible`,
  `is_checked` and the other element states, which `get` with `visible` reads.
- A wheel turns at the `x`,`y` it is given. The point was accepted and dropped,
  by `act` and by the engine, so the page scrolled instead of the list under
  it. In C++ it is `Page::mouse_wheel(dx, dy, x, y)`.
- `pages` with `action:"list"`, and the CLI's `tabs`, give each page's `title`
  and `url`; they gave only ids. On Firefox it is the `url` alone.
- Typing a long text gets time for its length: 10 ms a byte on top of the usual
  5 seconds, when the call sets no `timeoutMs`. Typing goes a key at a time, and
  20,000 characters failed at 5 seconds. `timeoutMs` goes up to 300000 for
  `act`, `wait` and `observe`, and the engine takes as much; they stopped at
  30000 and 120000.
- A sequence of `act` takes `{"action":"snapshot"}` and `{"action":"wait"}`
  steps, and the CLI's `batch` takes steps written as commands
  (`[["fill","e5","Ada"],["snapshot"]]`). A step of another shape is answered
  with an example of the right one.
- On Chrome a tab takes input whether or not it is the one in front. Input to
  one behind another, such as after `tabs switch`, waited until its deadline
  and failed. Such a tab now counts as visible, as on the SuiteCut engine, so
  its animations keep running.
- `--connect PORT` attaches to a running Chrome again. The request for its
  WebSocket address had an empty path, which Chrome answers with nothing; a
  full `http://` or `ws://` address worked.
- `select` is offered only for a `<select>`. A combobox or list box that a page
  built itself used to be offered it too, and always refused it.
- A failed action has an `error.code` of its own (`covered`, `disabled`,
  `readOnly` and so on, listed in the README), what it was `waitingFor`, and
  advice for that case, in place of `actionFailed` and one fixed text.
- An action that failed before any input went out says so: `act` and the C++
  batch helper answer `notSent`, not `outcomeUnknown`, when the control stayed
  covered, disabled, moving, hidden or read-only until the deadline, or had left
  the page. The engine tells them: a failed command's header has a `failure`
  with a `code`, what the action was `waitingFor`, `timedOut` and
  `input: "notSent"`. In C++ it is a `CommandError`. The engine kept that
  answer, but the client gave up at the same instant and never saw it; the
  client now waits up to 250 ms longer for an answer to a command that ran out
  of time.
- `act` refuses at once, with `dialogOpen` and `notSent`, while a dialog is
  open. It used to try until its deadline and then report that the action was
  delivered, when nothing had been.
- A tab that closes itself (`window.close()`) leaves `pages list`, and the tab
  that was active before it is active again. It stayed the active page, listed
  without a title or URL, and `observe` failed with "Native page is closed or
  unknown". The next `observe`, or the outline after an action, is of the tab
  that took its place, with the closed one in `closedPageId`. Input meant for
  the closed tab is not sent to another: `act` answers `pageClosed` and
  `notSent`. **Changed:** `pages close` also goes back to the tab that was
  active before, where it went to the main page. In C++, `Page::closed` and
  `Transport::page_closed` say whether the browser has closed a page.
- The `<summary>` of a `<details>` element is a control in an agent's
  observation: `button "Delivery options" [ref=e5] [expanded=false]`. It takes a
  click by its ref or its name; it was plain text, so an agent could not open
  what was under it. ARIA snapshots and role locators still give it no role, as
  in Playwright.
- `sc_client_call` returns `SC_TIMEOUT` for a command that got no answer by its
  deadline, not `SC_ERROR`.

Embedding (`embed.h`):

- An app built with the 0.1.0 to 0.1.2 header and linked to a newer shared
  library no longer has its stack overwritten: `sc_pointer_event_init` and
  `sc_wheel_event_init` wrote the size `main` gives those structs, which has
  grown. The functions now write the first size. In C and C++ the names are
  also macros over `sc_…_init_sized`, which is told the header's own size, so
  source code needs no change; a binding that cannot use a macro, Swift's for
  one, calls the `_sized` function with the size of its struct.
- A struct from any release is taken, not only the first and the newest, and
  only the fields its size covers are read.
- `sc_view_options` keeps its new `menus` field out of what was the first
  struct's padding, which an older app could leave uninitialised.
- `sc_view_next_frame` returns `SC_CLOSED` when no frame can come any more
  (the view was detached, the session handle closed or the engine exited) and
  returns at once if it was waiting. It used to time out for ever.
- `sc_session_close` no longer waits for a thread in `sc_session_next_event`,
  which could take the length of its poll. That call now returns `SC_CLOSED`.
- `find_package(SuiteCutClient 0.1)` no longer accepts 0.2 and later, and a
  shared library's soname has the minor version: before 1.0 a minor version may
  change the C++ API.
- A popup has the size its page gave `window.open`, no larger than the free
  part of the page's screen; it always had its opener's. Its tab in
  `sc_tab_list` has a `popup` with how the page asked for it: `disposition`
  (`tab`, `backgroundTab`, `popup` or `window`), `userGesture`, and the
  position and size it gave (the capability `tab.popup`).
- `sc_view_set_screen` tells a page which display its view is on and where:
  `window.screen`, `screenX`, `screenY` and an event's `screenX` are the
  display's, not the view's own size at 0,0 (the capability `view.screen`).
  Chromium gives the page the whole display as `availWidth` and `availHeight`;
  the free part the app names bounds popups.
- A page that sets no background is drawn on white, as in Chrome, and so are its
  popups. It was drawn on black. A screenshot with `omitBackground` is still
  transparent.
- A host can show the certificate a page was loaded with: `sc_tab_certificate`
  and `SC_EVENT_TAB_CERTIFICATE` (`tabs.certificate` and `tab.certificate`)
  give its subject, issuer, dates and SHA-256, and the TLS version, from the
  connection the page came over. An http or internal page says it has none.
- A development server's https certificate can be accepted on this machine. A
  refused certificate comes with the tab's `loadError`, and a host may accept
  it with `sc_tab_accept_certificate` (`certificate.accept`) when the server is
  `localhost`, `*.localhost`, `127.0.0.0/8` or `::1`: for that origin,
  certificate and profile, until the engine ends. The engine accepts none by
  itself, and any other host's is refused as before.
- A tab nobody sees can give its memory back. `sc_tab_sleep` (`tabs.sleep`)
  ends its renderer and keeps the tab, its title and its history; whatever
  needs the page next loads it again, with its `history.state` and, where the
  page allows, its scroll position. The page gets its `pagehide` event first, to
  save by. A tab is refused (`busy`) while a sleep would lose something: text
  typed or a form changed in it, a page that objects to being left, sound, a
  camera or a call, a connected device, something being sent or not yet
  answered, a title that changed while nobody saw it, a view, or anything the
  engine can't tell. The state inside a page's scripts is not kept. Tabs list
  `audible`, `capturing`, `edited` and `sleeping`.
- A host can mute a tab, and unmute it: `sc_tab_mute` (`tabs.mute`). It stays
  muted wherever it goes, asleep or not, and tabs list `muted`. A tab that
  starts to play says so at once (`tab.changed`, `audible`), where a host had to
  list its tabs to hear of it. One that plays from a script, with no player in
  the page, stays listed as `audible` until it ends.
- An agent of a shared session can list and save what its tab downloads
  (`download`), inside its files root. The tool has a group of its own,
  `downloads`, which a session has by default and `network` includes.
- An app chooses a sleep's times, and which of the softer reasons keep a tab
  awake, with `sc_sleep_options`. The defaults are Chrome's where it has one.
- Stop and a new address act at once on a tab that is waking up or recovering
  from a crash.

Iframes that move between processes:

- An iframe no longer disappears from every snapshot when something looks into it
  before its first page loads and that page is from the same site, such as an iframe
  whose first address brings no document. Chromium keeps the script context there and
  does not report it again; the engine threw it away.
- Going back or forward to a page that Chromium kept brings its iframes back. Chromium
  does not report them again, and the ones from the page's own site were missing from
  the frame list and from every snapshot. The engine now asks for them.
- A page stays readable when the process of an iframe in it dies. DevTools leaves
  such an iframe's session open and answers nothing on it, and a snapshot waited up
  to two seconds for each, so five of them used up the default deadline and every
  snapshot of the page failed. The iframe is now empty until it navigates again.
- An iframe that starts to move to another site's process and does not, because the
  navigation is replaced by one that brings no document, stays readable. The engine
  went on asking the DevTools session that had closed, and the iframe was missing
  from every snapshot until it navigated again.
- A removed iframe no longer comes back in the frame list when the process it was
  in reports on it late, and the frames inside an iframe whose process dies go with
  it.
- `page/frame_ownership.h` now decides which session speaks for a frame. Its test
  tries every order the reports can come in, and writes the
  [spec](model-checking/frames/SPEC.md).

Network requests:

- A request that Chromium stops reporting on now ends for the host, with the reason:
  one of a document that was replaced, of an iframe whose process died, or a shared
  worker's own script. Waits for it hung until their timeout, a wait for the network
  to be idle among them, and the page's cache could stay off.
- Requests made by a worker show the headers that were really sent and received.
- A request that takes longer than 30 seconds keeps those headers, and after a slow
  redirect one hop no longer shows the headers of another.
- A request that ends with its page, iframe or worker shows the headers that were
  really sent, if they were known by then. A redirect keeps those of its earlier hops.
- An iframe's navigation that a newer one overtook ends for the host also when the
  process that was to show it closed before it said anything.
- The page is no longer closed when a request is called off while its CORS preflight
  is held for a route, 30 seconds after a worker ends in the same situation, or when
  an iframe or worker goes away while a command about its requests is on its way.
- A route callback is not asked about a request that is already over, nor about a
  redirect by the id of the request before it.
- Removing the last route turns the cache on again also when a preflight was held at
  that time.
- A server that asks for a login twice in a row is answered both times. The request
  waited for good when the second question came before Chromium had confirmed the
  first answer.
- A binary request body that takes longer than a second to read can be read by the
  host. It was named and then taken back.
- Closing a page while request bodies are still being read no longer hands one of them
  to a page that is already gone.
- A second checker tries the orders in which all this can be reported, and writes the
  [spec](model-checking/network/SPEC.md). Both checkers, the recordings of real pages
  they replay and the bugs planted to test them are in
  [`model-checking/`](model-checking/README.md).

Hidden pages:

- On Linux, a page that is shown again after it hid no longer starts with the picture
  from before: a viewer, recording or stream gets the page as it is now. CEF answers a
  request to repaint with the pixels it still has, and the engine passed those on.

Security and packaging:

- On macOS, a session's default directory is now `suitecut-control` in the
  per-user temporary directory instead of `/tmp/suitecut-control-<uid>`, which
  another account could create first and so block every session. A name too
  long for that path still uses `/tmp`. Clients built before this change look
  only in `/tmp`; pass the same `--session-dir` to both to mix versions.
- The embed SDK connects only to a session socket owned by this user whose
  peer runs as this user; the socket path itself must not be a symlink.
- The release workflow builds from freshly fetched, hash-checked SDKs and
  unlocks the signing keychain only for packaging.
- A page, or a cross-origin frame in it, can no longer read a context's init
  scripts and binding bootstraps by fetching `suitecut-init://registry/snapshot`,
  nor its credential and settings state from the same scheme. The scheme now
  answers only a POST whose body is a random per-context key, which the engine
  hands to the renderer outside the page and sends from its own bootstrap.
  Init scripts that hold tokens were readable by any site in the context
  before this.
- An agent's files stay in one directory, its files root: the files it
  uploads, the downloads it saves, its recordings, traces, profiles,
  screenshots and compared images. A relative path is taken there; a path
  outside it, with `..`, through a symbolic link, or over an existing file is
  refused. This holds for a shared session's agent connections (`NAME.files`
  beside the socket), `suitecut-native-control --mcp` (`mcp.files`) and named
  command-line sessions (`NAME.files` in the session directory, `--output`
  included); `--files-root DIR|off` chooses another or none, for a named
  session when it starts. **Command-line change:** a named session's commands
  now name files in its root; a host script that passes paths elsewhere opens
  with `--files-root off`. The engine checks a download's save again where it
  writes it. The raw tools (the `devtools` group, `command`, `bidi`) are not
  held to the root.

Tabs that closed on things a page may do:

- A context with a `locale` opens pages that hold two iframes of the same other
  site, such as two embedded videos. The second iframe closed the tab while the
  page was loading: Chromium keeps one locale for each renderer process and
  refuses it a second time. Such iframes also keep their locale and time zone
  when the first of them is removed.
- `dragTo` survives its drop. A drop that removed an iframe, or that took longer
  than the command's deadline, closed the tab. The mouse button is let go and
  drag interception ends in every case now, and only the command fails when
  there is a failure.
- An iframe whose process is busy for more than 30 seconds no longer closes the
  tab that holds it. It stays paused until its process answers, and starts then.
  An iframe that cannot be set up stays paused too, so it never runs without
  its context's settings, and the rest of the page goes on.

`evaluate`, `url`, `title` and `content` on a `frame_locator` answer from that
iframe. They ran in the top page and gave its answer, without an error.

What a stream reports no longer contains the stream key, or a user name and
password in the destination. FFmpeg can only be given the address as an
argument, so the key is still visible in the machine's process list
([publishing](docs/native-publishing.md)).

A review of the whole code:

- An iframe in the page's own process that sits inside another process's iframe
  keeps its script contexts when that outer iframe's session closes. The engine
  dropped them, and the frame came back without a context when the frame tree
  listed it again. The iframe checker found it once it walked at random through
  sizes too large to try in every order
  ([model checking](model-checking/README.md)); the request checker's walks
  choose the same way now.
- A HAR's cookie `expires` was a date in 1970 for every `Expires=` on macOS.
- `addInitScript`, a context's `route`, `unroute` and `routeFromHAR` succeed
  when a frame or page of the context goes away while they are being
  registered. They reported a failure, and the init script stayed registered
  all the same.
- A command stream that ends badly, and an audio capture that fails, are
  reported from the browser's main thread. They were handled on the thread
  that noticed, which read and closed the page from there.
- When the output pipe breaks, the engine stops reading commands instead of
  waiting for ever on replies that cannot be written.
- A snapshot of a page with iframes fails the command, not the engine, when the
  parent's references are retired while a child frame is read. A `dialog`
  command to a page that was refused at creation fails too.
- A shared or service worker's body past 2 GiB reports its offset and size
  whole.
- Recording: a finished recording on macOS is copied to its place without
  holding the lock that every paint takes, so other pages no longer stall for
  the length of the copy, and a cancel or the stop deadline ends it. A
  recorder no longer spins a core after its page closes. **Linux change:** a
  recording to a path that exists is refused when it starts, as on macOS and
  as the files root already says, instead of replacing the file.
- Streaming: a stop at a low frame rate with sound ends at once instead of at
  the stop deadline.
- In a shared session, a `tabs` step inside `act` lists the owner's tabs and
  switches among them, and no more. It reached the `pages` tool the session
  keeps from agents, so one step could adopt and close another owner's tab or
  the person's.
- A control named with many places (`a in b in c …`) is found without trying
  every combination of readings first; thirty places took all memory.
- Chrome: an evaluation that meets a navigation is tried again as intended;
  the check looked for an error text the client never produces. On Chrome and
  Firefox one request that cannot be continued, such as one from a closed tab,
  no longer ends the whole connection.
- A lone UTF-16 surrogate in a page's string reads as U+FFFD instead of ending
  the connection. A page title longer than 512 bytes no longer breaks
  `tabs.list`.
- Firefox: console messages are recorded, and a click with `clickCount` 2 is a
  double click.
- Smaller: `add_default_cookies` writes to the default context on Chrome and
  Firefox, the C ABI answers a malformed command with `SC_INVALID_ARGUMENT`,
  a failed screenshot or PDF write leaves no partial file, and the command
  line's help names its MCP form as such.
- Removed: the startup cache preparation that nothing consumed
  (`init_startup_*`), the cookie visitor path the API client could not reach,
  `native/resource-policy`, which built three of the engine's checks a second
  time, and benchmark results from the Node package.

Unused code removed. The engine still answered commands that no client sends,
left from the removed Node SDK. None of it was reachable through the C++ or C
API, the agent tools or the command line:

- Tracing, JavaScript and CSS coverage, the developer debugger, exposed
  bindings, the virtual clock, WebSocket routing, locator handlers, the
  highlight, pick, suggest and normalize commands, custom selector engines,
  action pauses, predicate waits, and route handlers that match an address
  with a function.
- The engine's own HTTP client, which only API requests and `route.fetch` used.
  The engine no longer links curl, libpsl, Brotli or zlib, and the macOS embed
  kit builds OpenSSL alone.
- The work endpoint for the Node runner, the mouse backend that needs a CEF
  patch, the patch files for CEF 156.0.7, the tab-strip prototype, the shared
  memory transport for init scripts, and the Windows branches.
- The older competitor harness, benchmark results no script on `main` can make,
  and a packaging script for one outside app.
- The `ready` packet no longer lists capabilities that were always false, and
  the client no longer accepts packet types for the parts above.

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

### Native line changes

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
- Merge the macOS embed kit and the shared browser session: a signed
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

## Before 0.1.0

Releases up to 2.x were the Node.js/TypeScript tool that recorded narrated
product videos from Playwright tests. That code and its history are kept on the
`archive/node` branch and are not developed further.
