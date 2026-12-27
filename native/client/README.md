# Native browser control SDK

Standalone C++20 library and versioned C ABI for browser control. Applications
can launch the SuiteCut native engine over its binary protocol, installed
Chrome/Chromium over a private CDP pipe, or Firefox through WebDriver BiDi.
No Node.js process, npm package, CEF
headers, or browser automation dependency is needed to build or run the client.

See [architecture and package boundaries](ARCHITECTURE.md) for module ownership,
source packaging, embedding, and downstream installation checks.

The native client supports Linux/POSIX and a separately qualified macOS ARM64
build; see `docs/native-full-runtime-macos.md` for macOS scope and verification.
Browser binaries are distributed
separately from the client. Chromium and Firefox expose launch and attach APIs;
their supported command families differ and fail explicitly when unavailable.
The supported backends are SuiteCut CEF, external Chrome/Chromium and Firefox.
Safari/WebKit is not a supported backend.

## Simple agent tools

`suitecut/simple_agent.hpp` provides `SimpleAgent`, a synchronous C++ wrapper
over an `AgentDriver`. Its three tools are `observe`, `act`, and `wait`:

```cpp
#include <suitecut/simple_agent.hpp>

suitecut::AgentDriver driver(browser);
suitecut::SimpleAgent agent(driver);
auto observation = agent.call("observe", {{"boxes", true}});
// Choose a ref from this observation's snapshot or controls.
auto result = agent.call("act", {
    {"action", "fill"}, {"ref", "e1"}, {"value", "Hello"}});
auto ready = agent.call("wait", {{"text", "Saved"}, {"timeoutMs", 2000}});
```

`act` returns a fresh observation, including after an ordinary action error when
time permits. A short ref names one element until it leaves the page; a ref
whose element is gone is rejected. `act.actions` executes a list of already known UI actions in order,
stops on failure, and observes once. `wait` accepts rendered text, a URL, a ref
state, or a change from the previous observation. Calls share one deadline,
defaulting to five seconds and capped at 300 seconds (`timeoutMs` 1 to 300000); mutations are never retried.

`delivered` records browser acknowledgement (`null` means an uncertain outcome).
`effect` confirms only an optional visible UI condition; neither field proves
that an application task succeeded. Screenshot, frame, and dialog inspection
are modes of `observe`. The installed control executable's `--simple` mode
publishes only these three tools and rejects raw evaluation and driver calls.

`observe({"format":"outline"})` returns the page as text for a model to read,
and is what the CLI and MCP give agents by default:

```text
- banner
  - navigation "Global"
    - button "Products" [ref=e9] [expanded=false]
    - link "Pricing" [ref=e17]
  - link "Sign in" [ref=e19]
- main
  - heading "Files" [level=2]
  - text "Latest commit 2 hours ago"
  - textbox "Go to file" [ref=e60] [placeholder="Find a file"]
```

It is the page in reading order: one line per control, heading, landmark and
piece of text, with indentation for containment. Only a control has a `ref`,
which `act` takes; its states (`checked`, `expanded`, `disabled`, `selected`,
`required`, `readonly`, `invalid`, `focused`, `editable`, an input's `type`, a
slider's `value`) follow in brackets. A wrapper that names nothing and holds
fewer than two lines is left out and its lines move up, so depth shows the
page's structure rather than its markup. A container's name is printed when its
author gave one (a landmark, dialog, table or list) and not when it is only the
text inside it (a row or list item). Text already said by the control, heading
or container around it is not repeated, text broken up by inline markup is one
line, and a lone separator is dropped. A `<select>` says what is `selected` and
lists its options on one line without refs, since `select` sets it by name.
`type` and `editable` are left out where the role says as much. Field values are never printed and
nothing inside a password field is read. `interactive:true` leaves out images
and text, except around controls with one role and name (an "Edit" in every
row, an "Add to cart" on every card), which keep the text of their own row,
list item or card,
`urls:true` adds each link's target, `query` keeps the lines whose
role, name, text or placeholder contains it (ASCII case-insensitive) with the
containers around them, and `scope` reads one CSS subtree. `maxControls` and
`maxTextBytes` cut the outline only when a caller sets them, and `truncated`
says so. The reply carries `outline`, `controlCount`, `url`, `title` and
`revision`. On the pages the benchmark reads, the default outline is two to
five times smaller than the compact format while also carrying the page's
paragraphs, which the compact format leaves out; the interactive outline is
four to six times smaller.

A ref names one element for as long as it is in the page: the same element has
the same ref in every observation, a new element gets a new ref, and a ref whose
element is gone is retired. So the refs an agent holds stay good across
observations and actions.

A page that re-renders builds new elements for the same controls. An element
that takes the place of one that left takes over its ref: the same role and
name inside the same author-named containers, with no lookalike there before
or after, in the same document. A row's own text is not part of the place, so
a date or a count that changes does not break it; two identical "Delete"
buttons in one list are lookalikes, and neither inherits a ref. When the
engine reports that a ref's element is no longer in the page, which it does
before sending any input, `act` reads the page again and, if the ref was taken
over, acts on that element once and marks the result `relocated:true`; nothing
had been sent, so nothing is repeated. Otherwise it fails and the agent chooses
again from a new observation.

After an action an agent needs to know what the action did, not to read the
page again. `act` and `wait` with `response:"changes"`, and `observe` with
`delta:true`, return only that. Both are the default in the CLI and over MCP
once the agent has looked at the page a first time, which is always the whole of it;
`snapshot --full` and `delta:false` read it whole again. A
`query` always returns its matches, and a code script's `observe` the whole
page:

```text
  - banner
-   - button "Menu" [ref=e9] [expanded=false]
+   - button "Menu" [ref=e9] [expanded]
+   - menu
+     - menuitem "Settings" [ref=e41]
```

Lines marked `+` are new, lines marked `-` are gone, and the unmarked lines
above them are the unchanged lines they sit inside; the rest of the page is as
the agent last read it. The reply has `format:"changes"` with `added`,
`removed` and `unchanged` line counts, and an empty outline when nothing
changed. It compares with the outline last read in the same form (scope,
`interactive`, `urls`, `query` and limits), whatever was read in other forms
since; what a code script reads does not count as read by the agent. The
outlines after actions keep the `interactive` and `urls` an
observation asked for. When there is nothing to compare with, or the changes
would be most of the page (a navigation), the reply is the whole outline with
`reset:true`. `previousUrl` is present when the address changed. On GitHub,
opening the branch picker reads as about 650 tokens instead of the page's
7,300.

Before reading what an action did, `act` lets the page take the input in: it
waits until the document has been parsed, no navigation is under way, a link
that was followed has changed the address and its content has begun to arrive,
and nothing in the document has changed for 80 ms (800 ms at most on a page
that never goes quiet). That is about a tenth of a second for input that
changes nothing and as long as the navigation takes when one began, within the
action's deadline. `response:"none"` skips both the wait and the outline, and
`expect` replaces the wait with the caller's own condition.

With the SuiteCut engine `act` then waits, for up to two seconds, for the
answers to the requests the action started, and to those their answers led to,
since what a page shows often depends on them. It waits for calls and scripts,
not for pictures, beacons, streams or a request the page keeps repeating. With
`response:"none"` nothing is read, so nothing is waited for. The result says
what the action did beside the outline:

- `requests`: those that changed something or failed, such as
  `["POST /api/events 200"]`, without their query. A press on "Save" with no
  request in the list saved nothing on a server.
- `unsettled`: those still without an answer. Observe again before relying on
  the outline.
- `field`: after `fill` and `type`, `{"kept":true}`, or `kept:false` with the
  `value` the field has now, when the page reformatted, refused or cut the
  text. A password, card number or one-time code gives only its `length`.

An action the page did not take has an `error.code` (`covered`, `hidden`,
`disabled`, `offscreen`, `moving`, `readOnly`, `notFocusable`, `optionMissing`,
`optionDisabled`, `notApplicable`, `staleReference`, `dialogOpen`,
`pageClosed`), `error.waitingFor` with what was in the way, and
`error.recovery` with what to do about it. `execution:"notSent"` means that the page got no input.

When a tab closes itself, the tab that was active before it is active again.
The next observation is of the whole of that tab and has the closed one's ID in
`closedPageId`. An `act` that comes before it was meant for the closed tab, so
nothing is sent and the answer is `pageClosed`.

`observe` reads the page and every frame in it as one snapshot. While the
document or one of its frames is loading or being replaced the engine refuses
the read; `observe` reads again until it settles or the deadline comes.

`read` returns the page's text. For data, `read({"as":"table"})` returns every
table shown (or the one a `target` or `ref` is in) as `name`, `columns` and
`rows`, and `read({"as":"list"})` the page's main list of like items, whatever
its markup. Grouped headers are joined, spans filled in, and fields give their
value, except passwords, card numbers and one-time codes. `match` keeps the
rows with a text, `columns` some columns, `urls` adds each row's link.
`scroll:true` moves through a list that holds only the rows in view, or loads
more at its end, reads every row once and puts the list back; `find` stops at
the first row with a text and leaves it in view, so that the next `observe` has
its controls. When rows may be missing (the time ran out, or the page says it
has more) the answer has `complete:false`.

`observe({"format":"compact"})` returns the same controls as JSON, for a
program rather than a model: interactive controls with
their supported actions and separate text context. Inert layout nodes are not
advertised as controls, and neither is an image or wrapper that shows a pointer
only because it sits inside a clickable control: the cursor is inherited, and a
click on it reaches the control, which is listed already; a generic inside one
is kept, since it is there for a handler of its own. A nameless control
carries a short `label` read from its own visible text, whole or not at all,
and never from a field's typed or picked value or a rich-text editor's draft
(the snapshot flags a contenteditable editor `editable`, with `readOnly`), so
neighbours such as menu headers can be told apart. Nothing inside a field or
editor gets a label. An editor offers `fill`/`type`/`clear` like a text field,
and carries its `aria-placeholder` (or `data-placeholder`) as `placeholder`,
which deltas use to tell nameless editors apart. `scope` selects a CSS subtree, `query` filters literal
case-insensitive text, and optional `maxControls`/`maxTextBytes` bound the control
output when a caller sets them (by default there is no limit). Truncation is explicit. Compact input controls omit current values;
password values are also redacted by the underlying observation projection.

`observe({"format":"compact","delta":true})` compares semantic UI content
with the previous compact observation of the same page, scope and limits. A
compatible delta returns `changes` and a current `refIndex`, and matches a
nameless control by its `label`; the first call or
a scope change returns `reset:true` with controls. Refs follow the rules
above: an element keeps its ref, and a similar-looking node takes over a ref
only in the one case described there. Diffs flag ambiguity and suppress
removals when their input was incomplete.

`act` and `wait` accept `response:full|outline|changes|compact|delta|none`, and
the same `maxControls`/`maxTextBytes` as `observe` for the outline, changes,
compact or delta observation they return (other responses refuse them). The
C++ API keeps its existing full default. `none` avoids the wait for the page,
the post-action snapshot and their browser round trips. Inspect the UI before treating an acknowledgement as success. A
coordinate drag accepts `from:{x,y}`, `to:{x,y}`, and `steps` (default 20, at
least 1); mouse `event:doubleclick` is also supported.

A sequence of `act` can also read: `{"action":"get","kind":"value","ref"}`,
`{"action":"read",...}` and `{"action":"tabs","do":"switch","pageId"}` answer in
that step's result what the `get`, `read` and `pages` tools do. In a shared session a
`tabs` step only lists the owner's tabs and switches among them, since the session
opens and closes tabs itself. A step that opens a
dialog ends the sequence, unless the next step is the `dialog` action that answers
it.

Wherever `act`, `wait`, `get`, `read` or a driver tool takes a short ref, it also
takes a control's name as the outline prints it: `button "Save"`, `"Save"`, or
`button "Open" in "EX-2"` for the one in the row, list item, article or dialog
that says EX-2, under the heading EX-2, or in the region called so. `in` also takes a
role (`in dialog`), a role and a name (`in region "Refunds"`) or a ref (`in e12`),
and can be repeated. The name is looked up on the whole page when its step comes,
and the page is given a moment to bring the control, so a sequence can go on to
pages it has not read. A name that is the whole of a control's goes before one that is
a part; a part is taken only when it fits one control, and `matched` then says which. A
name that fits several fails with `ambiguous`, one that fits none with `notFound`; both
list the candidates with their refs and send nothing. Only controls that take the
action count: `fill` passes over a button of the same name.

Over MCP, and in the CLI with `--text`, these replies are shortened for a model:
fields that say an action went as asked (`delivered`, `execution`, `effect`,
`completion`, a kept `field`) and program counters are left out, a sequence's
`results` holds only the steps with something to say, each with its `index`,
beside the number of `steps` (and `done`, when not all were), and `notShown` says how
many unchanged lines were left out and how to read the whole page. Without
`--text`, and in the C++ and C APIs, every field is there.

## Native command-line sessions

The installed executable also supports one command per invocation. A named
session keeps a native worker and browser alive between invocations:

```sh
suitecut-native-control --session shopping --browser /usr/bin/chromium open https://example.com
suitecut-native-control --session shopping snapshot
# Choose the current Name control's ref from the returned controls.
suitecut-native-control --session shopping --response none fill e12 'Ada'
# With response none, the other refs from that observation remain available.
suitecut-native-control --session shopping click e15
suitecut-native-control --session shopping snapshot --scope '#checkout'
suitecut-native-control --session shopping screenshot --output checkout.png
suitecut-native-control --session shopping close
```

Use `help`, `help debug`, `tools`, or `profiles` for discovery without launching
a browser. Commands include ref/coordinate input, interpolated drag, conditional
waits, batches, tabs, viewport changes, frame inspection and text search. `call
TOOL JSON_ARGUMENTS` exposes an explicitly selected advanced native tool. A
`batch` takes a JSON array of steps, each written as its command
(`["fill","e5","Ada"]`) or as `act`'s fields; `wait`, `snapshot` and `find` are
steps too. `tabs` lists each tab's title and address (Firefox: the address). Use
`--` before arguments that begin with `--`; text is passed literally without a
shell. `--output FILE` saves JSON or screenshots in an exclusively created
mode-0600 file and returns its path and size. In a named session the file must
be in the session's [files root](#an-agents-files): a relative path is taken
there, and a screenshot without `--output` gets a unique PNG name there. Files
remain caller-owned after session close.

Only `open` starts an absent session. `status` reports the native worker PID;
`close` retires the owned browser before acknowledging shutdown. The idle timeout
defaults to ten minutes and is configurable at startup with `--idle-ms`.
Concurrent opens serialize startup, and each worker serializes browser commands
without creating a thread per request. IPC uses a private Unix socket, 4-byte
length-prefixed messages, peer checks, and deadlines; dispatched input is never
automatically replayed on timeout or disconnect. The default session directory
is `$XDG_RUNTIME_DIR/suitecut-control`, on macOS `suitecut-control` in the per-user
temporary directory when the socket path fits, and otherwise `/tmp/suitecut-control-UID`; override it
with a short absolute `--session-dir` owned by the user with mode 0700. Small
startup lock files remain after close to prevent lock-file replacement races.
Named sessions and exclusive CLI artifacts currently require POSIX.

## Capability groups for CLI and MCP

Named CLI commands and MCP default to `core`: the three agent tools, `profiles`,
and eight native navigation/read/tab/frame/viewport/get/upload/history tools.
`--tools network,state` adds both groups; `downloads`, `debug`, `media` and
`devtools` are also available. Every group includes core. `--tools all` exposes the complete
53-tool native driver plus the three agent tools and profile discovery. Hidden
tools are rejected.

| Group | Tools | In `suitecut-session` by default |
|---|---|---|
| `core` | `observe`, `act`, `wait`, `profiles`, `navigate`, `read`, `pages`, `frames`, `viewport`, `get`, `upload`, `history` | yes, without `pages` and `profiles` |
| `debug` | `evaluate`, `console`, `initScript`, `emulation`, `tracing`, `profiler`, `events` | yes, without `events` |
| `media` | `recording`, `pdf`, `image_compare` | yes |
| `downloads` | `download` (list, save, cancel) | yes |
| `network` | `network` (routes, request records, response bodies), `webmcp`, and `downloads` | no |
| `state` | `state`, `storage`, `credentials` (cookies, origin storage, the credential vault) | no |
| `devtools` | `devtools` (any DevTools protocol method), `submit`, `result`, `cancel` (an engine command of any family) | no |

A shared session's host manages tabs and profiles itself, so its agents have
no `pages`, `profiles` or `events` tool; with `--code on` (the default) they
have `code`.

The groups publish the same tools on every backend, but not all of them work
on every backend today. On SuiteCut's engine, the only backend
`suitecut-session` runs, `initScript`, `tracing` and `profiler` fail as unknown
commands, and the `network` tool answers only `harStart`, `harStop` and
`exportHar`: its `route`, `unroute`, `routes`, `requests`, `responses`, `body`,
`headers`, `credentials` and `offline` actions fail. `initScript` and those
`network` actions work on the Chrome/Chromium and Firefox backends; `tracing`
and `profiler` work on Chrome/Chromium only.

`devtools` is a group of its own because its tools reach what the others
gate. They can read every cookie, HttpOnly ones included, read response
bodies and intercept requests without `network` or `state`, and they can
switch off the tracking the engine's own waits depend on (`Network.disable`
on a page stops its network-idle waits, extra headers and offline). Add it for
an agent that debugs a site, and only where the host trusts the agent with
all of that. In a shared session an agent has it only from a grant that names
it; an agent that joins without a grant gets the session's other groups.

The `navigate` tool opens http, https, about and data URLs.
`--allow-schemes http,https,file` (a comma-separated list) changes that, for
example to let an agent load local files.

### An agent's files

A shared session keeps its agents' files in one directory, the files root:
`NAME.files` beside the session's socket (private to the user, like the
socket's directory), or the directory `--files-root DIR` names, made mode
0700 if it is missing (not `/`). Every file an agent's call names must be in it: the
files it uploads (`upload`, a batch's `upload`), the downloads it saves or the
download directory it sets (`download`), its recordings, traces and profiles,
its `image_compare` files and the file a `view.screenshot` writes. Before
anything reaches the engine the session:

- takes a relative path in the root, and refuses an absolute path outside it;
- refuses any path with a `..` component;
- resolves the parent directory, symbolic links included, and refuses it if
  it lands outside the root, so a link in the root leads nowhere else;
- opens a file to read with `O_NOFOLLOW`, so the file itself is never a link,
  and refuses a new file that is already there (a screenshot is created with
  `O_EXCL`; a download or recording may not replace a file);
- refuses a path whose directory is missing, rather than making it, except
  the directory a `download` `setDirectory` names, which it makes in the root.

A refusal is the typed error `path_refused`, with a message that says why; in a
batch it is the batch's `pathRefused` error, before any action is sent. An
agent's own programs are refused too: `ffmpegPath` and `ffprobePath` are the
host's (`--ffmpeg`, `--ffprobe`). An agent's `hello` reply names the root as
`files`; nothing in it is deleted when the session closes. A host's calls (role
`host`, and protocol 0) name files anywhere, as before.

The raw tools are outside the root: `devtools`, `submit`, `result` and `cancel`
(the `devtools` group), and `command`, `bidi` and a batch's `command` action,
which only `all` has. They send any DevTools method or engine command, and
those name files in ways no list of fields can follow: a video directory in a
new context, a path inside a base64 config, a `file://` navigation, an answer
to the page's file chooser. As the `devtools` group already reaches what the
`network` and `state` groups gate, it reaches files outside the root too; grant
it only to an agent the host trusts with the machine's files. Page data that
looks like a path (an IndexedDB `keyPath`, a cookie's `path`) is not a file and
is never checked.

`suitecut-native-control --mcp` holds its client to a files root the same
way, since an MCP client is an agent: `mcp.files` in the private session
directory (`--session-dir`, or the per-user default under
`$XDG_RUNTIME_DIR` or `/tmp`), or the directory `--files-root DIR` names. Its
`initialize` instructions name the root, and a refused call is a tool error
saying why. `--files-root off` takes paths as given, for a client the host
trusts with the machine's files.

A named command-line session is an agent's too, since an agent is what
usually runs it: its root is `NAME.files` in the session directory, set when
the session starts (`open --files-root DIR|off` chooses another or none).
Every command's files are held to it, and so is `--output`, which the command
line writes itself: a relative path is taken in the root, and a screenshot
with no `--output` goes there. A later command cannot move or lift the root;
naming another fails until the session is closed and opened again. This holds
against a page that talks an agent into naming a file; an agent that may run
`open --files-root off` itself can lift it, so a host that must hold one
opens the session for it, or uses a shared session's agent role. JSON lines
(no command, no `--mcp`) are a host's and check no paths unless
`--files-root DIR` is given.

The engine checks a download's save again where it writes it. An agent's
`saveAs` and `setDirectory` reach it with the root (`root` beside `path`), and
the engine then makes no directory, opens each one below the root with
`O_NOFOLLOW`, and links the finished file into place, which fails if a file
of that name is there, so a link or file that appears after the client's
check is not followed or replaced. A directory set with `setDirectory` is
opened that way again for each download that lands in it. The engine also
creates a recording exclusively, so it never replaces a file. A trace or
profile is checked only by the client, when it is asked for: a file that
appears at its path before the engine writes it is replaced. On Chrome and Firefox (`--backend
chromium|firefox`) the client writes the saved file itself, just after its
check, and that check is the guard.

In the C++ API this is `FilesRoot` in `suitecut/agent.hpp`:
`AgentDriver::set_files_root` holds a driver's calls to it, and
`AgentBatchOptions::files_root` a batch's.

Groups control the advertised tool surface; they are not a security sandbox:
capabilities such as navigation, uploads, or browser debugging still need a
trusted host. Named CLI invocations select groups per request; MCP keeps the
selected catalogue for the lifetime of the connection.

```sh
suitecut-native-control --session shopping --tools debug call evaluate '{"expression":"document.title"}'
suitecut-native-control --browser /usr/bin/chromium --mcp --tools core,network
```

The public C++ catalogue helpers live in `suitecut/agent_tools.hpp`. CLI and MCP
share these schemas and the same native implementation. The optional installed
[agent skill](skills/browser-control/SKILL.md) describes the CLI workflow; no
model, inference service, JavaScript runtime, or task planner is embedded in the
engine. Existing JSONL without `--tools` retains its original 53-tool catalogue,
and `--simple` retains exactly the original three-tool interface. In
[code mode](#code-mode) the catalogue is one tool whose scripts call these.

## Code mode

In code mode an agent writes JavaScript that calls the tools, instead of
making one tool call per step. A script keeps its own variables, loops and
conditions, and the agent gets back only what the script returns, so a page of
work costs one round trip and the observations in between never pass through
the model.

```js
// One call: add three rows, then report what the list holds.
for (const name of ['gamma', 'delta', 'epsilon']) {
  const page = await browser.observe({interactive: true});
  const box = page.outline.match(/textbox.*\[ref=(e\d+)\]/)[1];
  const add = page.outline.match(/button "Add" \[ref=(e\d+)\]/)[1];
  await browser.act({actions: [{action: 'fill', ref: box, value: name},
                               {action: 'click', ref: add}], response: 'none'});
}
return await browser.get({kind: 'count', selector: '#list li'});
```

The code is the body of an async function. Every tool of the selected groups
is a method, `await browser.NAME(args)`, taking the same arguments and giving
the same result as the tool; `sleep(ms)` waits; `console.log`, `warn` and
`error` lines come back in `logs`. The reply is
`{ok, result, logs, calls, durationMs}`:

- `result` is what the script returned, as JSON (`null` when it returned
  nothing). A value that is not JSON fails the run.
- A tool call that fails throws an `Error` with the tool's message, which the
  script may catch. So does an `act`, `wait` or `observe` whose answer is
  `ok:false`: the error has its `code`, and `result` is the whole answer, with
  `execution` and the observation. Uncaught, an error ends the run with
  `ok:false` and `error`: the
  message and the script's own frames, such as `at inner (code:2:26)`. What
  earlier calls already did on the page stays done; nothing is retried.
- `calls` counts the tool calls made. Calls a script did not `await` still
  run, in order, before the run ends; calls made together with `Promise.all`
  run one at a time.
- `timeoutMs` bounds the whole run (default 60000, no maximum). A run past it
  is stopped, a script stuck in a loop included, and answers `ok:false` with
  `timedOut:true`. A tool call in flight at the deadline finishes first.

Three ways in:

```sh
# MCP or JSON lines: the one published tool is code; its description is the API.
suitecut-native-control --browser /absolute/browser --mcp --code --tools core,media
# A named session: code is one more command. `code -` reads standard input.
suitecut-native-control --session shopping --tools media code 'return (await browser.read()).title'
# What scripts can call, as TypeScript; no browser is launched.
suitecut-native-control api media
```

`--code` publishes `code` alone, and the groups of `--tools` decide which
tools its scripts reach (`core` by default); a tool outside them is refused
inside a script as it is outside. Its MCP instructions describe the loop to
an agent. A script that returns a screenshot or PDF as it got it
(`return await browser.observe({mode: 'screenshot'})`) reaches an MCP client
as an image or document block. In a named session a run ends five seconds
before the session's `--timeout-ms`.

In C++, `suitecut/code_mode.hpp` has the same pieces: `code_api(catalog)`
gives the TypeScript declarations, `code_tool(catalog)` the tool definition,
and `CodeRunner` runs a script against whatever the host's callback lets it
call:

```cpp
#include <suitecut/code_mode.hpp>

suitecut::CodeRunner runner(browser);
auto reply = runner.run({{"code", "return await browser.read()"}},
                        [&](const std::string& tool, const suitecut::Json& arguments) {
                          return driver.call(tool, arguments);
                        });
```

Scripts run in the browser's own JavaScript engine, so nothing is embedded
here and the SDK still has no runtime of its own. The script page is an empty
page in a context of its own, created on first use and closed with the
runner:

- It is not the website. It has no document of the site and reaches pages
  only through `browser.*`; the site cannot see it. It shares no cookies or
  storage with the agent's pages, is not listed by `pages`, and opening it
  does not put the page being driven in the background.
- `globalThis` lasts from one run to the next, for data a later script needs.
  A run that times out loses the page and `globalThis` with it; the next run
  starts in a new one.
- `location` and `window` are the script page's own. Code that navigates or
  reloads that page (`location.href = url`, where `browser.navigate({url})`
  was meant) ends its run with an error saying so. Every step first checks
  that the page is still the runner's empty one, so a site that loaded there
  is never asked for the script's next call nor handed a tool's result.
- It is the agent's own code running with a browser page's abilities
  (`fetch` included), so, like the tool groups, code mode shapes how tools
  are used and is not a security sandbox. Website text in results is
  untrusted data; a script should never evaluate it.

The session service offers the same tool: `agent.call` with `tool:"code"`
runs a script on one tab over the tools the caller's grant allows, and stops
at its next call once a person takes the tab (see
[the session protocol](../../docs/embedding/api-design.md)).

Checked on SuiteCut's engine, through `suitecut-native-control` and through a
running `suitecut-session`, and on Google Chrome (macOS); the Firefox backend
goes through the same calls but has not been run.

## Build and install

```sh
cmake -S native/client -B build/native-client -DCMAKE_BUILD_TYPE=Release
cmake --build build/native-client -j 2
ctest --test-dir build/native-client --output-on-failure
cmake --install build/native-client --prefix "$PWD/build/native-client-install"
```

Use `-DBUILD_SHARED_LIBS=ON` for a shared library. A downstream CMake application
can use `find_package(SuiteCutClient CONFIG REQUIRED)` and link `SuiteCut::Client`.
Headers are installed under `include/suitecut`, and the C ABI is declared in
`suitecut/client.h`. `suitecut/embed.h`, in the same library, adds sessions,
tabs, views, input and events for apps that embed a SuiteCut runtime (see
[the embedding design](../../docs/embedding/api-design.md)). C programs may need to select the C++ linker when linking
the static library manually. For a static CMake consumer, enable both `C` and
`CXX` in `project(... LANGUAGES C CXX)`; the imported target selects the linker.
The shared C ABI also works in a C-only project.

Build dependencies include a C++20 compiler, threads, OpenSSL and ZLIB. Chromium recording
defaults to `/usr/bin/ffmpeg` and `/usr/bin/ffprobe` at runtime; supply absolute
`ffmpegPath` and `ffprobePath` recording options to use another installation. Ordinary control,
PNG decoding/comparison, TLS and the credential vault do not launch those tools.

The optional full-runtime archive adds the SuiteCut engine, CEF resources and
FFmpeg/ffprobe alongside this SDK. `suitecut-native-record` discovers those
bundled executables relative to itself and records without Node.js; use `--help`
for CEF page-audio and external Chromium options. The separate SDK-only archives
still do not contain browsers or media binaries. See `docs/native-full-runtime.md`
in the repository for the full-runtime recipe and qualification limits.

The engine path must be absolute. Keep its runtime libraries and resource files
together. Temporary profiles are created and removed by the client; an explicit
profile remains owned by the caller. Sandboxing stays enabled unless the caller
explicitly supplies a browser switch disabling it.

## Installed Chrome/Chromium

The same C++ browser, context, page and locator facade can launch an unmodified
installed Chrome/Chromium. This backend does not load or require SuiteCut's CEF
runtime or its resources:

```cpp
#include <suitecut/browser.hpp>

suitecut::LaunchOptions options;
options.executable = "/usr/bin/chromium"; // Absolute path to the installed browser.
options.headless = true;
auto browser = suitecut::Browser::launch_chromium(options);
auto page = browser.main_page();
page.navigate("https://example.com");
auto title = page.evaluate("Promise.resolve(document.title)").as_string();
auto screenshot = page.screenshot();
browser.close();
```

Alternatively set `options.backend = suitecut::BrowserBackend::chromium` and use
`Browser::launch(options)`. The default backend remains `BrowserBackend::cef`.
`Browser::ready()` identifies the selected backend, and `Browser::version()`
returns its browser version. `LaunchOptions::arguments` forwards explicit
browser switches. Use a separate profile; the SDK owns and removes a temporary
profile when `profile` is empty.

C callers use `sc_client_launch_chromium(&options, &client, &error)` after
`sc_launch_options_init(&options)` and setting `options.executable`. It uses the
existing `sc_launch_options` layout and ABI version 1. `sc_client_launch` keeps
its CEF launch behavior.

The installed example prints browser version, title and a semantic observation:

```sh
build/native-client-install/bin/suitecut-native-chromium /usr/bin/chromium \
  https://example.com
```

Launch mode owns its process and uses `--remote-debugging-pipe`; it opens no
debugging TCP port. Attach mode uses the SDK's native HTTP/WebSocket
client and borrows a browser the caller started with remote debugging enabled:

```cpp
auto attached = suitecut::Browser::connect_chromium("9222");
// Also accepts ws://127.0.0.1:9222/devtools/browser/ID.
auto page = attached.main_page();
auto title = page.title();
attached.close(); // Detach; the caller's browser stays open.
```

Visible launch mode (`headless = false`) still uses the private debugging pipe.
Chromium enables its `AutomationControlled` runtime feature for that pipe, so
`navigator.webdriver` is normally `true` in both visible and headless launches.
This is browser behavior, not a SuiteCut JavaScript override. Visible mode does
not promise an undetectable browser. Caller-owned attachment can report a
different value depending on the browser's original launch switches.

To use Chrome's debugger attachment behavior, start a separate browser with a
specific **nonzero** port, then connect through the existing attach API:

```sh
chrome_profile=$(mktemp -d "${TMPDIR:-/tmp}/suitecut-debug.XXXXXX")
"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" \
  --remote-debugging-address=127.0.0.1 --remote-debugging-port=9222 \
  --user-data-dir="$chrome_profile" --no-first-run --no-default-browser-check
```

```cpp
auto browser = suitecut::Browser::connect_chromium("http://127.0.0.1:9222");
auto page = browser.main_page();
page.set_viewport(1280, 900);
auto webdriver = page.evaluate("navigator.webdriver");
browser.close(); // Detaches; the caller still owns the Chrome process/profile.
```

Choose an unused port; `--remote-debugging-port=0` has different automation
semantics. Do not add `--enable-automation` or `--remote-debugging-pipe` to this
launch. On the locally tested Chrome 155.0.8059.85 for macOS, both visible and
`--headless=new` launches with a specific nonzero port exposed
`navigator.webdriver == false` without feature overrides or injected scripts.
Verify the value on the installed browser; other versions can behave differently.
Headless Chrome still exposes other headless signals and was flagged by several
detectors in this configuration. CDP commands do not require `webdriver` to be
true. Keep the debugging listener local, and close the caller-owned browser
before removing its temporary profile. The default SDK-owned launch continues
to use its private pipe and automatic process/profile cleanup.

The CEF transport acknowledges complete network request-body transfers on its
existing I/O thread after admitting their exact chunks into the event
queue. This keeps command replies moving even when the application is not
polling events. Raw `networkbody` and `contextnetworkbody` packets remain
available through `Transport::poll`; callers should not acknowledge them again.
The SDK places no count or size limit on incomplete bodies; they are released when
their page, context or worker closes. Queued packets are subject to `max_event_bytes`
only when the caller sets it; receipt controls have a 30-second deadline.

Numeric ports, HTTP(S) discovery and WS(S) browser URLs are supported, including
remote hosts. No Node or JavaScript runtime is needed by either connection mode.
Attached Chromium browsers retain their caller-owned
default context; create an explicit `new_context()` for SDK-owned tabs. Creating
tabs in the caller's default context is refused. Release held keys/buttons
before detaching; automatic restoration of held inputs is not guaranteed.
Core
controls include navigation, Promise evaluation, open-shadow-root CSS and
semantic locators, form controls, trusted CDP pointer/keyboard input, semantic
observations with document-bound references, PNG/JPEG/WebP screenshots,
viewport changes, isolated contexts/pages, cookies, and raw `Page::devtools`.
Independent asynchronous requests use the existing asynchronous transport API.
Ordinary commands execute in order. A narrow continuation queue allows
`Page.handleJavaScriptDialog`, `Fetch.*`, `Debugger.*`,
`Runtime.runIfWaitingForDebugger` and `Runtime.terminateExecution` DevTools calls
to unblock an active evaluation or navigation. Applications poll raw CDP events
and send those continuations themselves. Chromium uses four fixed control
threads: pipe/socket I/O, ordinary commands, continuations and deadlines. One
media worker is created lazily on first recording/tracing/profiling use and
blocks while idle.
The two command queues share the caller's optional `max_pending` limit (none by
default); requests do not create threads.

Queue deadlines and explicit cancellation settle their futures independently.
Cancellation cannot undo work already dispatched, and a dispatched slow Promise
can delay later ordinary commands. Input is never retried after a request is
retired. Closing the browser interrupts pending input delays so shutdown does
not wait for their full duration.

The generic command API has a backend-specific scope. CEF-only commands and
unimplemented features return explicit errors. The coverage table below records
the native Chromium surfaces and remaining limits. Raw CDP access remains
available for applications implementing additional Chromium features.

The standalone integration executable accepts a browser path and writes a JSON
report plus a viewport PNG. Repeated `--browser-arg` options forward arguments:

```sh
build/native-client/suitecut-native-chromium-real-browser \
  --browser /usr/bin/chromium --output /tmp/chromium-proof/results.json
```

It uses a self-contained data URL and needs no server or network connection.
It is separate from the default tests because an external browser is required.

## Firefox and authenticated remote connections

The public Firefox backend uses native WebDriver BiDi and the same core page,
locator and agent interfaces:

```cpp
suitecut::LaunchOptions options;
options.executable = "/usr/bin/firefox";
auto browser = suitecut::Browser::launch_firefox(options);
auto page = browser.main_page();
page.navigate("https://example.com");
auto title = page.title();
// Page::bidi(method, params) exposes the actual BiDi protocol.
```

`Browser::connect_firefox(endpoint, options)` attaches to a caller-provided BiDi
WebSocket endpoint. Native input targets each real frame with local BiDi
coordinates, including cross-origin frames. Firefox downloads use native BiDi
download policy and lifecycle events. Geolocation, timezone, locale and the
user-agent string use native BiDi emulation. Media/CSS preferences and active
download cancellation use Gecko's native browsing-context and Downloads APIs.
The SDK does not replace `matchMedia` or `navigator` JavaScript APIs.

Owned Firefox launches enable `-remote-allow-system-access` for these privileged
automation operations. An attached caller browser must already have that
explicit Firefox permission to use media emulation or download cancellation.
The SDK never restarts it or changes its profile to acquire permission; missing
permission returns an actionable error. Media overrides retain their original
values for restoration before disconnect. Ordinary BiDi operations remain
available without privileged access. BiDi context UUIDs belong to a session;
reconnecting can assign new UUIDs to the same surviving caller tab.

Firefox serves WebDriver BiDi on a localhost port with no authentication, unlike
the Chromium backend's private pipe. Any local process that finds the port can
drive the browser, and with `-remote-allow-system-access` run privileged script
as the browser's user. Use the Firefox backend only on machines where other
local accounts are trusted.

Firefox's native HAR collector is separate from Chromium's CDP implementation.
Firefox does not implement Chromium CDP, WebMCP, browser tracing or Chromium
capture helpers. Unsupported screenshot/PDF options, user-agent platform or
Accept-Language overrides, and other backend differences return explicit errors.
The Chromium capability table does not establish Firefox parity. The new
download/emulation/HAR workflow passed 75 checks across nine scenarios on each
of CEF, Chromium and Firefox, in both Release and ASan/UBSan builds. Cross-frame
drag has limits on some backends.

Firefox158 supports same-context pointer dragging. Cross-context dragging and
draggable HTML5 drag-and-drop are rejected before input: the tested stock
runtime pins held frame-origin input to the child, its headless drag service is
unavailable, and the native headless mouse route does not supply held-button
state. The SDK does not fabricate DOM drag events to conceal those limits.

## Shared downloads, emulation and HAR

The same C++ page methods, C ABI raw commands and native agent families address
CEF, external Chromium and Firefox. The following contract is shared; browser
capabilities and runtime proof remain specific to each backend.

| Family | Shared surface | Behavior |
| --- | --- | --- |
| Downloads | `set_download_directory`, `downloads`, `download_status`, `cancel_download`, `download_path`, `save_download` | Native page-owned download IDs; `inProgress`, `completed` or `canceled` state; actual downloaded bytes |
| Media | `emulate_media` / agent `emulation` | Media type, color scheme, reduced motion and forced colors; contrast where supported; omitted fields retain their values, and JSON `null` clears the named override |
| Other emulation | `emulate_geolocation`, `clear_geolocation`, `emulate_timezone`, `emulate_user_agent` | Actual browser engine overrides; unsupported extra fields fail explicitly |
| HAR | `start_har`, `stop_har`, `export_har` / agent `network` | HAR 1.2 output; `start_har({{"content","embed"}})` captures bodies, while `"omit"` excludes response body text and retains available POST data |

On macOS, Chromium refuses geolocation while the OS denies location to the
browser or Location Services is off, even for a granted origin. In that state
only, a granted context with `emulate_geolocation` gets a JavaScript fallback
in its pages: `navigator.geolocation` and `permissions.query` answer from the
emulated position. Otherwise geolocation is the browser's own. The fallback
exists because DevTools permission overrides can't reach CEF request contexts
([CEF #4379](https://github.com/chromiumembedded/cef/issues/4379)), and it
should be removed once that is fixed (see [the macOS geolocation fallback](../browser/README.md#macos-geolocation-fallback)).

Download directory policy applies to a browser context; individual records and
ID-based operations remain scoped to the owning page. Local paths and save
destinations must be absolute. Firefox checks completed sources against the
canonical directory captured when that download began. Remote Firefox download
metadata is available, but its browser-host files cannot be read or copied from
the SDK host. Download completion and cancellation are established by native
events. Inspect the actual result after a deadline or cancellation because a
dispatched operation may already have changed browser state.

Firefox 158 has no per-context contrast override, so `contrast` returns an
explicit capability error. Its native print medium uses light color matching;
print and screen/dark combinations follow the engine's real CSS behavior.

The SDK does not cap or evict HAR entries or bodies; they are kept until the capture
restarts or the page closes. CEF output is filtered to the capturing page and
admits one active capture per context. Unsupported options and unavailable native body data
must remain explicit rather than appearing as captured empty content. These
APIs do not implement a complete archive/replay system.

`Context::grant_permissions` and `clear_permissions` scope grants to a browser
context and origin. Supply an explicit HTTP(S) origin before creating pages;
Firefox can infer it only when existing context pages share one nonopaque
origin. Unsupported permission descriptors fail explicitly. Firefox snapshots
the exact native permission entry and expiry before granting, then restores it
on clear/close because the native permission store is persistent. That snapshot
requires the same explicit privileged permission on an attached Firefox.

For authenticated CDP/BiDi connections, `LaunchOptions::connect_headers` supplies
HTTP headers for discovery and WebSocket upgrade. `tls_ca_file` adds a PEM trust
source; `tls_client_certificate` and `tls_client_key` provide an optional PEM
client-certificate pair. TLS verifies both the peer chain and hostname/IP;
there is no insecure-verification switch. Headers cannot replace managed
WebSocket handshake fields. These are connection options, distinct from page
HTTP request headers:

```cpp
suitecut::LaunchOptions remote;
remote.connect_headers["Authorization"] = "Bearer TOKEN_FROM_HOST";
remote.tls_ca_file = "/absolute/path/to/ca.pem";
auto browser = suitecut::Browser::connect_chromium(
    "wss://browser.example/devtools/browser/ID", remote);
```

The C ABI adds `sc_client_launch_firefox`, `sc_client_connect_firefox` and
`sc_client_connect_remote`. The last accepts a separately initialized
`sc_connection_options` structure for TLS/authentication, preserving the ABI-v1
`sc_launch_options` layout.

## Drive the browser from an agent

`suitecut-native-control` retains one browser session and accepts one JSON
request per line. It is a native executable; the host supplies the agent or
model. Each request produces a structured result or error on stdout:

```sh
build/native-client/suitecut-native-control --browser /usr/bin/chromium
```

```json
{"tool":"tools"}
{"tool":"navigate","arguments":{"url":"https://example.com"}}
{"tool":"snapshot","arguments":{}}
{"tool":"fill","arguments":{"target":{"kind":"label","value":"Email"},"text":"person@example.com"}}
{"tool":"click","arguments":{"target":{"kind":"ref","value":"REFERENCE_FROM_SNAPSHOT"}}}
{"tool":"get","arguments":{"kind":"title"}}
```

The legacy full driver catalogue contains **53 tools**, including semantic/ref actions,
frame targets, file uploads, screenshots,
PDF, waits, history, shared-context tabs, state, semantic diffs, and the network,
dialog, console and emulation families. `tools` returns the authoritative input
schemas. `submit` returns a request ID; `result` polls it while `events` and
dialog/DevTools continuations remain usable. `cancel` retires it without
replaying input. Check the page before repeating any dispatched mutation.

For an MCP host, configure the installed executable directly as a stdio server:

```json
{
  "mcpServers": {
    "suitecut": {
      "command": "/absolute/install/prefix/bin/suitecut-native-control",
      "args": ["--browser", "/usr/bin/chromium", "--mcp"]
    }
  }
}
```

MCP defaults to the core capability group described above; add `--tools all`
for the complete driver catalogue. `--connect 9222` attaches instead of launching; `--backend firefox --browser
/usr/bin/firefox` selects Firefox/BiDi; `--backend cef --browser
/absolute/path/to/suitecut-browser` selects CEF. `--connect-header Name:value`,
`--tls-ca`, `--tls-cert` and `--tls-key` configure remote connections.
`--profile`, repeated
`--browser-arg` values, and `--headed` are also supported. `--fps N` sets the
SuiteCut engine's frame rate (60 by default). The engine keeps every response
body readable after the fact through a second network agent; a host whose tools
are fixed and leave out the `network` and `devtools` groups (MCP, JSON lines
with `--tools`, `--simple`) starts it without, which saves a few CPU-seconds
over a session of page loads, and `--response-bodies` or `--no-response-bodies`
says so explicitly. A host whose tools also leave out `debug` cannot take an
event off the queue or wait for a request, so the engine sends it no request or
response events and the client holds none; `--events` or `--no-events` says so
explicitly. Without events the
client drops whatever a poll would have returned, a route's paused request and a
dialog included, so a host that routes requests keeps them on. A named session
picks its tools per command and keeps both. Closing stdin retires
the session. MCP screenshots are image content; PDFs are embedded resources.
Website observations and WebMCP descriptions/results are untrusted page data.
On the tested Chrome 156 runtime, WebMCP uses the real
`document.modelContext.getTools()` API and passes the selected live
`RegisteredTool` plus a parameter object to `executeTool`. The driver returns
JSON metadata without the record's cyclic Window reference, then reacquires the
matching record for explicit invocation. Duplicate names require an origin or
frame scope. Legacy browser `listTools`/testing APIs are also supported when
present. WebMCP requires browser support and may require experimental feature
flags; absence is an explicit error.

C++ applications can call `AgentDriver::tools()` and
`AgentDriver(browser).call(name, arguments)` from `suitecut/agent_driver.hpp`.
The driver creates no model runtime or per-call threads. Keep one driver per
ordered agent session and serialize its calls. `Agent::run` remains the time-limited
batch interface for dependent actions with optional UI postconditions.

## Credentials, image comparison and capture artifacts

`suitecut/credentials.hpp` provides `CredentialVault`, an authenticated encrypted
store with private POSIX paths. Applications supply the
master password and attach a shared vault using
`AgentDriver::set_credential_vault`. Agent `credentials` actions save/list/remove
records or explicitly log in through native form actions. Responses contain
names/status, never saved secret values. Guarded login is available on the
native Chromium and Firefox backends; the vault itself is browser-independent.
Login checks the saved origin inside each private DOM fill operation, including
locator waits. Guarded fills use native DOM value setters and JavaScript
input/change notifications; the final submit uses trusted browser input.
A submitted login still needs a UI
readback to confirm its outcome. Direct C++ `CredentialVault::get` returns the
credential to its application caller.

The CLI accepts `--credential-vault /private/path/vault` and
`--credential-password-env ENVIRONMENT_VARIABLE_NAME`. It reads and removes that
master-password environment variable before launching browser/encoder children.
Browser cookie/storage snapshots remain a separate plaintext JSON interface;
they are not automatically persisted in the encrypted vault.

`suitecut/image.hpp` decodes/encodes static PNG and compares RGBA pixels with a
per-channel tolerance, optional alpha comparison, dimension reporting and exact
changed-pixel counts/ratio. It supports all standard PNG color types/depths and
Adam7, validates CRC/order/zlib streams, and enforces image/byte limits only when
the caller sets `ImageLimits`. APNG is
rejected; color-profile/gamma conversion and perceptual similarity are not
performed. Optional diff PNGs mark changed/missing pixels magenta and unchanged
pixels transparent. Dimension mismatches use the documented bounding canvas.
The native `image_compare` tool reads two PNG paths, or captures the active page
when `actualPath` is omitted; `diffPath` must name a new output file:

```json
{"tool":"image_compare","arguments":{"expectedPath":"/absolute/baseline.png","channelTolerance":3,"diffPath":"/absolute/new-diff.png"}}
```

The `recording` agent tool (in the `media` group) records the active page to a
new video file on SuiteCut's engine and on external Chromium, with one set of
fields:

```json
{"tool":"recording","arguments":{"fields":{"action":"start","path":"/absolute/new.mp4","fps":60,"audio":true}}}
{"tool":"recording","arguments":{"fields":{"action":"stop"}}}
```

`start` takes `path` and optionally `fps` (default 30) and `ffmpegPath`;
`stop` finishes the file and returns its details, `cancel` abandons it and
`status` reports progress; when the page has no recording it answers
`{"phase":"idle"}` on SuiteCut's engine and, on external Chromium,
`{"state":"idle"}` or the last finished recording's details. A page records one video at a time. What else `start` takes depends
on the browser, and a field the browser in use does not take is refused by
name:

| | SuiteCut engine | External Chromium |
| --- | --- | --- |
| Output | `.webm` (VP9/Opus); `.mp4` on macOS (hardware H.264/AAC) | Silent `.mp4` or `.webm` |
| Size | `width`, `height`: the exact output size, by default the engine's capture size | `maxWidth`, `maxHeight`: bounds on the captured frames |
| Sound | `audio: true` adds the page's sound | None |
| Bounds | `maxFileBytes`, a file-size quota (none by default) | `maxDurationMs`, `quality` |
| Other actions | `pause`, `resume` | None |
| Helpers | `ffmpegPath` | `ffmpegPath`, `ffprobePath` |

The engine names a recording by an ID that its later commands must carry; the
tool keeps it for the page, so `stop`, `status`, `cancel`, `pause` and `resume`
take no other field. A `stop` that fails for another reason than the recording
being gone leaves it reachable for another try. When a call names no
`ffmpegPath` or `ffprobePath`, the tool uses the host's
(`AgentDriver::set_media_tools`), else `/usr/bin/ffmpeg` and
`/usr/bin/ffprobe`. `suitecut-native-control` sets them at startup to the
`ffmpeg` and `ffprobe` beside it, which a full runtime bundles, or to
`--ffmpeg FILE` and `--ffprobe FILE`; a named session keeps the ones its `open`
started with. `suitecut-session` does the same for its agents.

In C++, `Page::start_recording/stop_recording/recording_status/
cancel_recording` are the external Chromium recorder, and
`Page::command("recording", ...)` reaches the engine's own protocol
(`outputPath`, `framesPerSecond`, `width`, `height`, `audio`, `ffmpegPath`,
then `recordingId`). Chromium also has `start_tracing/stop_tracing` and
`start_profiler/stop_profiler`, with `tracing` and `profiler` agent tools.
Recording accepts any positive output FPS. Source frames are resampled to that
output timeline; output FPS is not a promise of distinct compositor frames at
that rate. A Chromium recording uses a source spool and an FFmpeg/ffprobe
finalization helper, with metadata alongside the video. Trace/profile JSON and
media artifacts are created exclusively. These features have separate runtime
validation; their presence does not imply Firefox support.

## Browser-control coverage

The table below was drawn up in October 2026 against the public command
inventory of agent-browser 0.39.1. It describes the Chromium backend; CEF
retains its native engine's command availability. This is an independently implemented native browser SDK and agent
tool interface. It does not include that product's AI chat application,
installer/updater or provider ecosystem. The vault, image and media features
above are independent native implementations. Implemented surfaces
are listed in the table below.

| Control family | Native surface | Scope and limits |
| --- | --- | --- |
| Launch and connect | Chromium/Firefox launch/connect, C ABI remote connect | POSIX; CDP or BiDi; HTTP(S)/WS(S), authentication headers, verified TLS and optional client certificates |
| Tabs and contexts | `Browser::new_page/pages`, `new_context`, driver `pages` | Launched-browser tabs share storage; explicit contexts isolate it; attached caller-default tab creation is refused |
| Navigation/history | `navigate`, `go_back`, `go_forward`, `reload`, driver `history` | Commit, DOM-content, load and bounded network-idle waits |
| Agent observations | `observe`, scoped observations, driver `snapshot/diff` | Document-bound real element refs; semantic diff ignores ref churn |
| Locators and getters | CSS, role/label/text, placeholder/test ID, alt/title, `nth`, getters | Open shadow roots; strict targets and deadlines |
| Frames | `frame`, nested `frame_locator`, frame targets in driver tools | Resolve frame IDs or selector paths; same- and cross-origin/OOPIF controls |
| Pointer/keyboard/forms | Click/double-click, hover, drag, focus, fill/type, keys, select/check | Native CDP input; inspect outcomes after failure/cancellation |
| File upload | `Locator::set_input_files`, driver `upload` | Absolute local files or one directory on a `webkitdirectory` input; multiple files and clear; no in-memory upload API |
| Waits | Locator/page/frame waits; driver `wait_for` | URL, predicate, text, selector/state and load-state controls |
| Screenshots | PNG/JPEG/WebP, clip/full page, masks/color/style, animation handling | Main-document/open-shadow masks; framed masks and disabling animations across frames fail explicitly |
| PDF | `Page::pdf`, driver `pdf` | CDP paper dimensions/options; unsupported convenience option names fail explicitly |
| Downloads | Configure directory, list/status/cancel/path/save | Browser-local filesystem; GUID-owned artifacts and main-frame download records |
| Network and HAR | Requests/responses/body, HAR start/stop/export | Journals and HAR metadata kept until cleared or page close; not a full traffic archive/replay system |
| Routes | Context-scoped glob continue/abort/mock; raw `Fetch.*` | Static rules and explicit host-managed CDP continuations; no JavaScript callback runtime |
| Headers/auth/offline | Context/page setters | Extra HTTP headers, HTTP Basic challenge credentials and offline mode |
| Console/errors/dialogs | Typed journals and dialog replies; driver families/events | Event history kept until cleared or page close; modal continuations can unblock active evaluation |
| Init scripts/media | Add/list/remove init scripts; media emulation and raw DevTools | Context-scoped scripts; additional CDP emulation remains explicitly addressable |
| Browser state | Cookie APIs, storage get/restore, driver `state` | Context cookies and current-origin local/session storage; restore applies once to the current origin; no deferred-origin or IndexedDB/service-worker state |
| Credentials | `CredentialVault`, driver `credentials` | Host-configured encrypted store; secret values are not returned by agent tools; login submits actual form actions |
| Agent/MCP/WebMCP | `AgentDriver`, JSON lines, MCP stdio, page WebMCP tools | Host supplies the agent/model; WebMCP requires the browser API |
| Trace/video/profiling | Typed Chromium capture and agent families | Exclusive artifacts, FFmpeg finalization for MP4/WebM; Firefox helpers explicitly unavailable |
| Pixel comparison | `decode_png/encode_png/compare_png`, driver `image_compare` | Native PNG/ZLIB; exact channel tolerances, dimension changes and optional diff; no perceptual/color-profile comparison |
| Native escape hatch | Asynchronous transport, events, `Page::devtools` | Backend-specific commands; unsupported operations return errors |

Populated file/directory selections use native CDP. Clearing a selection uses
JavaScript `input`/`change` notifications with `isTrusted:false`.

The new HTTP workflow executable embeds its fixture server in C++ and exercises
actual frames, uploaded/downloaded bytes, network interception, storage and
agent tool calls without Node:

```sh
build/native-client/suitecut-native-chromium-workflows \
  --browser /usr/bin/chromium --output /tmp/chromium-workflows/results.json
```

## API and agent control

`suitecut/browser.hpp` provides browser, context, page, and locator objects.
`suitecut/transport.hpp` exposes asynchronous requests and event polling for all
native engine command families. `suitecut/json.hpp` supplies owning JSON values.
The agent example demonstrates native launch and browser interaction:

```sh
build/native-client/suitecut-native-agent /absolute/path/to/suitecut-browser
build/native-client/suitecut-native-command /absolute/path/to/suitecut-browser \
  '{"command":"evaluate","expression":"40+2"}'
```

```cpp
#include <suitecut/browser.hpp>

suitecut::LaunchOptions options;
options.executable = "/absolute/path/to/suitecut-browser";
auto browser = suitecut::Browser::launch(options);
auto context = browser.new_context();
auto page = context.new_page();
page.navigate("https://example.com");
auto observation = page.observe(); // Native accessibility nodes and references.
// Agent selects an observed ref, then calls page.get_by_ref(ref).click().
auto title = page.evaluate("document.title").as_string();
// Destruction closes owned resources. Explicit close reports shutdown errors.
browser.close();
```

`suitecut/observation.hpp` adds `compact_observation(page.observe(), options)`
and stateless `observation_diff(previous, current)`. Compact output retains
actionable references, states and ancestor context (each node's `parent`
indexes a shared `ancestors` table, so output stays linear at any depth), with explicit truncation
flags when a caller sets node, text or scan limits (`ObservationOptions` has no
limit by default). Differences ignore reference-only
changes; ambiguous duplicate controls remain explicit. These helpers run in the
client after a full engine snapshot; they reduce model input, not DOM traversal.
Use `page.locator(selector).observe()` to capture a specific real subtree on a
large page. Each successful scoped capture replaces the active references in
that frame; omitted references expire, while retained elements keep their tokens.

`suitecut/agent.hpp` provides `Agent::run(page, actions, options)` for an
ordered list of native actions, with optional final observation. For example:

```cpp
#include <suitecut/agent.hpp>
#include <suitecut/observation.hpp>

auto result = suitecut::Agent::run(page, suitecut::Json::array{
  suitecut::Json{{"action", "fill"}, {"target", suitecut::Json{{"kind", "label"},
    {"value", "Email"}}}, {"value", "person@example.com"}},
  suitecut::Json{{"action", "click"}, {"target", suitecut::Json{{"kind", "role"},
    {"value", "button"}, {"name", "Continue"}}}}
});
auto structured_result = result.json();
```

The complete action list is validated before execution. Execution stops on the
first failure; subsequent actions are marked skipped. Acknowledged successes
are marked completed. A failed action is `notSent` when the engine says that
no input went out, for example because the control stayed covered or disabled
until the deadline: it can be repeated. Any other failure is `outcomeUnknown`.
Inspect the page before repeating that one. Actions are
sequential, not an atomic transaction, and the helper does not retry them.
These are C++ helpers; the C ABI continues to expose individual raw commands.

`AgentBatchOptions::max_duration` defaults to 60 seconds and caps the entire
batch, including readbacks and its final observation. Each command receives the
smaller of the page timeout and the remaining batch time. The caller's page
timeout is unchanged. Budget failures retain whether a mutation was sent or
acknowledged, and later steps stay skipped.

An action can optionally include `expect: {kind, target, value}`. Kinds are
`inputValue`, `text` (textContent), and `count`; `url` accepts only `kind` and
`value`. Checks read once and compare exactly. For example:

```cpp
suitecut::Json email{{"kind", "label"}, {"value", "Email"}};
auto result = suitecut::Agent::run(page, suitecut::Json::array{
  suitecut::Json{{"action", "fill"}, {"target", email}, {"value", "person@example.com"},
    {"expect", suitecut::Json{{"kind", "inputValue"}, {"target", email},
      {"value", "person@example.com"}}}}
});
```

An acknowledged action has `effect: unverified` unless a supplied check matches.
A match sets `confirmed`, confirming that specific UI state at readback time.
A mismatch sets `unconfirmed`, stops the batch, and keeps `execution: completed`
because input was already acknowledged. Readback errors leave the effect
unverified. Evidence includes kind/matched without echoing expected or observed
values. Errors identify validation, action, verification, or observation phase.

`suitecut/visual.hpp` adds an optional capture-aware pointer path:

```cpp
#include <suitecut/visual.hpp>
suitecut::VisualController visual(page);
auto capture = visual.capture(); // CSS-scale viewport PNG by default.
// Send capture.png, capture.id and its pixel dimensions to the agent.
visual.click(capture.id, image_x, image_y); // Coordinates in that exact PNG.
```

Captures retain actual PNG dimensions, the effective CSS crop, and independent
pixel-to-CSS scales. `VisualCaptureOptions::clip` is viewport-relative CSS;
partially outside crops are intersected with the viewport. Set `scale` to
`device` for native HiDPI pixels. The controller retains one metadata entry and
no second PNG copy. Capturing again retires the old token. A matching click
attempt consumes its token even if validation or input fails; tokens expire
after 30 seconds. Document identity, viewport, scroll and scale are rechecked
before input. The checks add browser round trips and cannot detect every DOM
layout shift or eliminate the final check/input race. Captures are viewport
only and refuse pinch zoom. Other mutation of the same page must be serialized.

These independently authored additions adapt ideas reviewed in
[Cua Driver](https://github.com/trycua/cua/tree/7487f66931c696f55c392476eda2c1698376604c/libs/cua-driver/rust/crates/cua-driver-core).
They add no Cua runtime or model dependencies. Existing native locator and
held-input cleanup paths remain responsible for their own input lifecycles.

The equivalent C entry point is `sc_client_launch`. Initialize options with
`sc_launch_options_init`, set `options.executable`, and submit command objects
with `sc_client_submit` or `sc_client_call`. Each returned `sc_packet` exposes its
header and payload through length-bearing accessors. Use `sc_packet_destroy`,
`sc_request_destroy` and `sc_client_destroy` to release the corresponding handles.
`sc_client_ready` supplies the native handshake and capability metadata.
The plain C command example launches once per invocation; agents should retain
one library client across actions to avoid repeated browser startup.

Raw requests are JSON objects containing a `command`, a `pageId` where needed,
and that command's fields. The transport assigns `version` and an increasing
request `id`; the SDK places no size limit on the serialized command. Raw responses retain the original header and binary payload,
including engine `ok:false` error responses. The typed facade checks engine
errors. Binary buffers are moved between the decoder, queue and consumer.

For the CEF backend, the engine's existing commands for navigation, input,
locators, evaluation, contexts, network, storage, downloads, recording and
streaming remain accessible through the generic transport. This is protocol access, not a claim that every
JavaScript convenience method has a typed C++ equivalent. Advanced route,
binding, dialog and predicate callbacks require polling their events and
sending the appropriate engine continuation command. The client runs no user
callbacks on its I/O thread, so application work cannot block response decoding.

For agents, use semantic observations and their engine-issued references rather
than retaining DOM handles unnecessarily. Multiple independent requests may be
submitted before awaiting their futures; dependent actions must retain their
order. Cancellation is explicit, and dropping a future does not cancel browser
work. A command deadline also initiates remote cancellation and retires local
pending state. Waiting for a C request with a shorter timeout leaves that
request usable for a later wait or cancellation.

## Memory and lifetime

By default the transport sets no limit on pending commands, outgoing command
bytes, queued events or payload size (`max_pending`, `max_event_bytes` and
`max_payload_bytes` default to 0, meaning no limit); CEF and Chromium enforce their
own limits. Raw frame transmission is on demand. Poll subscribed events regularly:
without a limit, undrained events stay in memory. A caller who sets
`max_event_bytes` gets that bound: disposable media events may then be dropped
under pressure, while critical event overflow fails the connection instead of
losing a callback that browser work depends on. `JsonLimits` and `ImageLimits`
also default to no limit.
Completed futures and packets belong to the application; retaining an arbitrary
number of completed results also retains their buffers. Caller-set queue limits
do not cap application-owned results. JSON preserves exact signed 64-bit integers and
uses finite doubles for larger numeric values. Its strings are Unicode scalar
values: a lone UTF-16 surrogate that a page's string carries is read as U+FFFD.
Use raw packet payloads if you need to preserve lone surrogates from JavaScript.

C++ objects use RAII. C callers must destroy returned packets and request handles
with their matching functions. Those objects may outlive the client handle;
client destruction still closes the browser. Destroying any handle requires
that no concurrent call is using that same handle. Request results are consumed
once. The C ABI catches exceptions and returns status/error data.

Shutdown closes engine stdin, waits for graceful exit, and escalates within the
owned process group if necessary. The library reaps its direct child and does
not change process-wide SIGPIPE handling or install itself as a subreaper.
Applications supervising arbitrary descendants should retain their own process
supervisor; processes that deliberately escape the owned group are outside
this transport's ownership. Windows transport is not implemented.

Pages draw at the launch frame rate even when nothing shows them. A host
with many tabs and few on screen sets `LaunchOptions::hide_background_pages`
(`suitecut-session` does): the engine hides each page 30 seconds after the last
command, viewer, frame subscription, recording, stream or screenshot trace
that needed it, and shows it again before the next one runs. A hidden page
keeps its memory, network and scripts; it stops painting and animation
frames and its timers are throttled, as a background tab in Chrome.

What that means for a host, as `cpp.hidden-pages` and `cpp.hidden-media`
check it:

- Captures need no preparation. A screenshot, PDF, recording, or an
  agent's observe or act on a hidden page is a command: it shows the page,
  which paints at once, and captures what the page shows now. The page
  hides again 30 seconds after the last of them, so an agent working a tab
  does not make it flicker between its steps.
- A viewer attaching to a hidden page gets a frame of it at once, never the
  picture from before it hid, and input paints as fast as on a page that
  never hid.
- A page that navigates by itself while hidden loads its new document
  hidden. A reload or navigation the host asks for is a command and loads
  visible.
- A tab playing sound hides like any other, and its sound keeps playing, as
  in Chrome. Muted video is hidden, and Chromium pauses it until the tab is
  shown.
- The engine takes a page's sound only for a recording or stream with
  `audio: true` on it, and plays what it takes so a person still hears it.
  CEF starts taking it when the page starts making sound, so such a
  recording gets sound that starts after it, and none of a sound already
  playing when it started. A page whose sound was taken stays drawn until
  that sound stops (Chromium keeps a captured tab drawn), then hides as
  usual. This holds after a stream switches to another page too: the page it
  left stays drawn until its sound stops. Without `hide_background_pages` the engine takes every page's
  sound, as before, and pages play none aloud.

## Sanitizers and fuzzing

```sh
cmake -S native/client -B build/native-client-asan \
  -DCMAKE_BUILD_TYPE=Debug -DSUITECUT_CLIENT_SANITIZERS=ON
cmake --build build/native-client-asan -j 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
  ctest --test-dir build/native-client-asan --output-on-failure
```

The client includes strict JSON tests, fragmented/corrupt packet tests,
deterministic mutation fuzzing, C ABI tests and fake-engine lifecycle tests.
Browser integration and measured workload tools are kept separate from the
default test run because they require a built native runtime. Sanitizers on
this library do not instrument the separately compiled CEF/Chromium library.

## Independent reads

The engine manages its internal background worker threads automatically from
CPU affinity and container CPU quotas. Workers start on demand and are reused
within a shared pool. Normal SDK calls require no worker or request
window setting; the SDK uses one persistent I/O thread for browser communication.
The example below is an optional way to overlap independent application reads.

The `suitecut-native-read-window` example submits independent evaluations through
the existing asynchronous transport, using a sliding window of four requests by
default (any positive window size is accepted). It creates no request worker threads.
Each consumed result opens a slot for the next request; output is streamed in
submission order, so a slow earlier request can delay replenishing the window.
`LaunchOptions::max_pending` is set to the window size. Each request has a
30-second deadline, and an error cancels the remaining outstanding request IDs.
Cancellation is best effort and does not undo work already performed.

```sh
build/native-client/suitecut-native-read-window /absolute/path/to/suitecut-browser
build/native-client/suitecut-native-read-window /absolute/path/to/suitecut-browser 4 \
  'document.title' 'location.href' 'document.readyState'
```

The sample reads the initial page. Applications can use the same window with
their existing pages by supplying each page's `id()` as the request's `pageId`.
The caller must ensure expressions are read-only and independent; arbitrary
JavaScript can mutate the page, and this example does not inspect or sandbox it.
Keep dependent navigation, input, and verification steps ordered, as in
`Agent::run`. Pending requests are limited by the window, but results retained by application
code still consume application-owned memory.

Each output line contains `index`, `pageId`, and `nativeResult`. The latter is
the original evaluation envelope returned by `response_json()`, including
`result` and any `exceptionDetails` or unserializable-value metadata. Engine
`ok:false` responses fail the example; JavaScript exception metadata remains in
the output. This differs from `Page::evaluate()`, which converts JSON-compatible
values and throws for JavaScript exceptions or unsupported values. See
[`examples/read_window.cpp`](examples/read_window.cpp) for submission, windowed
storage, deadline, and cancellation handling.

## Test package layout

`tests/unit` holds browser-free checks, `tests/integration` holds real-browser
workflows, and `tests/support` holds test-only engines/fixtures. The test directory
owns an explicit `CMakeLists.txt`; missing test sources fail configuration. Target
names and root build-directory executable paths remain stable.

Local presets `release` and `sanitizers` configure bounded builds and labeled CTest
checks. Build `client-unit-binaries` for unit checks or `client-cef-binaries` for the
sixteen C++ CEF workflows. Run browser qualification through `python3 tests/cef` from
the repository root. See [the regression guide](../../docs/cef-regressions.md).
