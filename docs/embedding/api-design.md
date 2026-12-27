# Embedding API and session protocol

This document specifies the session service (`suitecut-session`) that lets an app
and its agents share one browser, the session protocol it speaks (protocol 1, and
the older unversioned protocol 0 it still answers), and the C ABI in
[`suitecut/embed.h`](../../native/client/include/suitecut/embed.h). The code is in
[`native/client/session/`](../../native/client/session/) and
[`native/client/src/embed/`](../../native/client/src/embed/); the macOS kit that
ships it is described in [the embed kit](embed-kit-macos.md).

Where this document names a host app, it means any app that embeds suitecut. Part 1
describes behaviour the service and engine already have; Part 2 specifies the
versioned contract. Where `embed.h` and a sketch here differ, the header is right.

File names below refer to:

- `control_session.cpp`, `host.cpp`, `protocol.cpp`:
  [native/client/session/](../../native/client/session/)
- `surface_output.mm`, `surface_output.h`:
  [native/browser/](../../native/browser/)
- `capture.cc`, `commands.cc`, `lifecycle.cc`, `navigation.cc`, `input.cc`,
  `frames.cc`: [native/browser/page/](../../native/browser/page/)

## Part 1: What exists today

### Session protocol 0 (as implemented)

There is no version field; this document calls it protocol 0.

**Location.**

- The socket is `<dir>/<name>.sock`. `<dir>` is `--session-dir`, else
  `$XDG_RUNTIME_DIR/suitecut-control`, else on macOS `suitecut-control` in the
  per-user temporary directory (`getconf DARWIN_USER_TEMP_DIR`) when the
  socket path fits there, else
  `/tmp/suitecut-control-<uid>`.
- The directory must be a real directory owned by the user with no group or
  other permission bits. The socket is made 0600.
- A client checks the socket's type, owner and mode before connecting.
  The embed SDK also requires the peer to run as the same user, and the
  socket path itself must not be a symlink.
- Startup is serialised by `flock` on `<dir>/<name>.lock`.

**Starting and stopping.**

- `suitecut-shared-session --session NAME --browser ABS --profile ABS [--scale 1|2] [--view-fps 1-240] [--session-dir DIR] [--idle-ms N] start|status|close`.
- `start` forks a worker (`setsid`, `umask 077`) and waits up to 35 s for its
  readiness message on a pipe. It then sends `_session_status` and prints the
  reply; the exit status is 0 when it is ok.
- The defaults are scale 2 and an idle timeout of 30 minutes.
- The worker exits when it is idle with no connection open, on
  `_session_close`, or within about a second after the engine dies.

**Framing.** Each message is a 4-byte little-endian length followed by that
many bytes of JSON. Length 0 is refused, and there is no other size limit.

**Connections.**

- Every accepted connection runs on its own detached thread and carries any
  number of request and reply pairs, one at a time.
- The peer's user id must equal the server's (`getpeereid`); otherwise the
  connection is dropped without a reply.
- Once bytes arrive, the whole message must arrive within 2 s. A
  reply has 10 s to drain.
- A malformed message or an expired deadline ends the connection with no
  reply.
- A connection limit exists in the code (`busy`), but the shared session passes 0,
  meaning no limit.

**Service requests.** These need no owner and are handled before the tab
logic:

| Request                               | Reply `result`                                         |
| ------------------------------------- | ------------------------------------------------------ |
| `{"request":{"tool":"_session_status"}}` | `{running:true, pid, session, idleTimeoutMs}`        |
| `{"request":{"tool":"_session_close"}}`  | `{closed:true, session}`, then the whole service closes |

**Owner requests.**

- Every other message must carry `owner`, a non-empty string of
  `[A-Za-z0-9._:-]` with no length limit.
- The first of these keys present decides the request: `request`, `tabs`,
  `view`, `watch`, `catalog`.
- A reply is `{"ok":true,"result":…}` or
  `{"ok":false,"error":{"code","message"}}`.
- An exception that escapes the handler produces `{"ok":false,"error":{"message"}}`
  with no `code`.

| Key and op            | Fields                                                       | Result                                    | Effect on control                                    |
| --------------------- | ------------------------------------------------------------ | ----------------------------------------- | ---------------------------------------------------- |
| `request`             | `page`, `request:{tool, arguments?}`                         | the tool's result                         | refused on a `human` tab; `unclaimed` becomes `agent` after the call |
| `tabs` `list`         | –                                                            | `{tabs:[{page,url,title,control,generation}], cursor}` | –                                         |
| `tabs` `open`         | `by: agent\|human` (default `agent`), `url?`                 | the tab                                   | `agent` if by an agent, else `unclaimed`             |
| `tabs` `close`        | `page`                                                       | `{closed:true}`                           | –                                                    |
| `tabs` `navigate`     | `page`, `url` or `history: back\|forward\|reload`            | the tab, after the commit                 | becomes `human`                                      |
| `tabs` `take`         | `page`                                                       | the tab                                   | becomes `human`                                      |
| `tabs` `release`      | `page`                                                       | the tab                                   | `human` becomes `unclaimed`; otherwise unchanged     |
| `view` `attach`       | `page`, `port` (bootstrap name, at most 128 bytes)           | `{enginePid}`                             | –                                                    |
| `view` `detach`       | `page`                                                       | `{detached:true}`                         | –                                                    |
| `view` `screenshot`   | `page`                                                       | `{base64, mimeType:"image/png"}`, CSS scale, viewport only | –                                   |
| `view` `resize`       | `page`, `width`, `height` in CSS px                          | `{width,height}`                          | –                                                    |
| `view` `input`        | `page`, `event`                                              | `{delivered:true}`                        | a press, key or text makes it `human`                |
| `watch`               | `cursor`, `timeoutMs` (0 to 25000, default 20000)            | the list and the new `cursor`             | –                                                    |
| `catalog`             | –                                                            | the tool definitions                      | –                                                    |

Input events:

- `{kind:"mouse", action:"move", x, y}`
- `{kind:"mouse", action:"down"|"up", button:"left"|"right"|"middle", clickCount}`
- `{kind:"mouse", action:"wheel", deltaX, deltaY}`
- `{kind:"keyboard", action:"down"|"up", key}`
- `{kind:"keyboard", action:"insertText", text}`

There are no modifier fields; modifiers are keys sent down and up in turn.

**Tools.**

- The catalog is `agent_tool_catalog("core,debug,media,downloads")` without `pages`,
  `events` and `profiles`. Because of how
  `core` is narrowed
  ([agent_tools.cpp:54](../../native/client/src/agent/agent_tools.cpp)),
  it includes `observe`, `act`, `wait`, `navigate`, `read`, `frames`,
  `viewport`, `get`, `upload`, `history`, the debug group (`evaluate`,
  `console`, …) and the media group (`recording`, `pdf`,
  `image_compare`). It does not include the driver's `dialog` or
  `screenshot`, nor `devtools`, `submit`, `result` and `cancel` (raw protocol
  access), which are a group of their own that a service has only when
  started with it (`--tools …,devtools`; `SC_SESSION_DEVTOOLS` in `embed.h`).
- A ref such as `e12` is rewritten to a driver target.

**Error codes.**

| Code | When |
| ---- | ---- |
| `invalid_owner` | `owner` is missing or malformed |
| `invalid_request` | an unknown key or op, or a missing field |
| `unknown_tool` | a tool outside the catalog |
| `unknown_page` | the page is missing or belongs to another owner |
| `human_in_control` | an agent call on a tab a person holds |
| `invalid_url` | a URL that is not http or https |
| `invalid_input` | a malformed input event |
| `unsupported` | no engine process id, so no frames |
| `navigation_failed` | the navigation did not commit |
| `page_crashed` | the tab's renderer crashed; navigating recovers it (protocol 1) |
| `engine_exited` | the engine connection died |
| `failed` | any other exception |
| `busy` | the connection limit; `tabs.sleep`: the tab holds something a sleep would lose, or can't tell (protocol 1) |
| no code | an exception in the connection loop |

**Control.**

- Each tab has `owner`, `control` (`unclaimed`, `agent`, `human`),
  `generation` and `url`. `generation` moves only when `control`
  changes.
- The URL follows the engine's `navigation` packets. Titles are read with
  `Runtime.evaluate` on every list, with an 800 ms timeout per tab.
- A popup gets its opener's owner and control.
- Page 1 belongs to nobody.

### Frame handoff on macOS (as implemented)

**Receiver setup.**

- The receiver checks a receive right into its bootstrap namespace under a
  name of its choosing.
- The name reaches the engine as `surfaceOutput {port}`, and the engine gets a send right with
  `bootstrap_look_up`.
- Both processes must share a bootstrap namespace.

**Surfaces.**

- The engine allocates its own NV12 surfaces: `CVPixelBufferCreate` with
  `kCVPixelFormatType_420YpCbCr8BiPlanarFullRange` (`420f`), IOSurface
  backed and Metal compatible. It then releases the pixel buffer, keeping
  only the IOSurface.
- Up to 4 surfaces exist per output, and all are replaced when the frame
  size changes.
- CEF's BGRA surface is converted by a Metal compute kernel with BT.601
  full-range coefficients on sRGB-encoded values. An open popup (a
  `<select>` list) is composited in.
- Sides are rounded down to even numbers.
- The paint callback waits for the GPU to finish, because CEF's surface is
  borrowed only for the callback.

**Message.** 64 bytes:

| Part | Content |
| ---- | ------- |
| header | `COPY_SEND` to the receiver, complex, `msgh_id` `0x47425331` (`'GBS1'`), no reply port |
| descriptor | one port descriptor: a `MOVE_SEND` right from `IOSurfaceCreateMachPort` |
| inline data | `u32` magic `'GBS1'`, `u32` width, `u32` height, `u32` reserved 0, `u64` timestamp (µs of `mach_absolute_time`) |

- The send uses `MACH_SEND_TIMEOUT` with a zero timeout, so it never waits.
- A full queue drops the frame. A dead port ends the output, and the engine
  forgets it.

**Reuse.**

- The surface sent last is never drawn into next. Another surface is reused
  only when `IOSurfaceIsInUse` is false. With none free and 4 in existence,
  the frame is dropped.
- "In use" is the system-wide use count. A host that wraps each received
  surface in a `CVPixelBuffer` counts as a use.
- A receiver that holds only the Mach right, or looks the surface up without
  raising its use count, can have it drawn into while it reads. Nothing
  documents this rule.

**When frames are sent.**

- Only while the page paints. Attaching asks for one paint so the viewer
  starts with a picture.
- `port: null` detaches.
- With only this viewer and no other consumer, the CPU readback is skipped.

**Scale.** The frame size is the CSS viewport times the page's scale: the
view's own, or the session's `--scale` (default 2), while a view shows the
tab, and 1 otherwise (see "Per-view scale, rate and format" below).

**Who checks whom.**

- The engine trusts whatever name it is given; the name travels over the
  private socket.
- The receiver checks the audit trailer: the sender's process id must be
  `enginePid`.
- Only the process id is compared, not its version number.


### Per-view scale, rate and format

A view asks for the frames its window needs. `hello` lists `view.scale`,
`view.fps` and `view.format.bgra` on macOS when the session takes these:

| Request | Param | Meaning |
| ------- | ----- | ------- |
| `view.attach` | `scale?` | Device pixels per CSS pixel, 0.25 to 8: the window's backing scale. Left out, the session's `--scale` (2 by default). A tab nobody watches draws at 1 and returns to 1 when its view detaches. The page's first frame to the view is at this scale. |
| `view.attach` | `fps?` | The page's frame rate while the view shows it, 1 to 240 (a whole number): the display's refresh rate, 120 on ProMotion. Left out, the session's `--view-fps` (default 120). The page returns to the engine's rate (60) when the view detaches. |
| `view.attach` | `format?` | `"nv12"` (the default, as before) or `"bgra"`. |
| `view.resize` | `scale?` | A new scale with the new size, when the window moves to a display of another scale. Left out, the page keeps its scale. |

Replies say what applies: `view.attach` returns `{view, engine:{pid},
scale, fps, format}` and `view.resize` `{width, height, scale}`. A context
that emulates a device (`deviceScaleFactor`) keeps its own scale, and the
reply says so. Out-of-range values are `invalid_input`; another format is
`unsupported`.

Frames are still made only when the page changes. A still page sends none
at any rate, so asking for 120 costs nothing until something moves.

**Frame format.** The message is the same 64-byte `'GBS1'` message for both
formats. The surface's pixel format says which it is:

- `"nv12"`: `'420f'`, BT.601 full range, two planes, sides rounded down to
  even. The engine converts CEF's BGRA with a Metal compute pass.
- `"bgra"`: `'BGRA'` (`kCVPixelFormatType_32BGRA`), one plane, 8 bits per
  channel, premultiplied, opaque pages at alpha 255, exactly the CSS size
  times the scale rounded up (odd sides allowed). The engine copies CEF's
  pixels with a blit; nothing is converted or subsampled, so text keeps its
  color edges. The surface is tagged with the page's color space
  (`kIOSurfaceColorSpace`, sRGB when CEF gives none), so a layer can color
  match it.

A receiver that asks for BGRA must accept `'BGRA'` surfaces; one that
doesn't ask gets NV12 as before. In both, the copy finishes before the paint
callback returns: CEF paints a later frame into its surface after that, so
the engine can't hand the copy to the GPU and return. The message's
timestamp is when the engine received the paint, so a receiver's clock
minus it is the engine's whole share of a frame's latency.

### Input that doesn't wait, wheel phases, zoom, find and menus

`hello` lists `input.notify`, `input.batch`, `input.wheel.phase` and
`view.zoom`, and with host events also `find` and `view.menus`.

**Input as notifications.** `input.pointer`, `input.wheel`, `input.key` and
`input.text` may be sent without an `id`: the session gets no reply and
sends none. Each goes to the engine at once without waiting for the one
before, in the order sent. A notification the session refuses, or the
engine fails, comes back as an `input.failed {view, op, code?, message}`
event. Any request with an `id` on the same connection first waits for the
input sent before it, so a `view.screenshot` or `tabs.navigate` sees it.

```json
{"v":1,"op":"input.pointer","params":{"view":4,"action":"move","x":120,"y":80}}
```

**`input.batch`** `{view, events:[{op, …}]}` sends 1 to 1000 events in order
and answers once, `{count}`, when the engine has taken them all. Each event
is an input op's params without `view`, with its `op`
(`input.pointer|wheel|key|text`). A batch with an invalid event sends none
of it (`invalid_input`); one the engine fails is `failed`.

```json
{"v":1,"id":9,"op":"input.batch","params":{"view":4,"events":[
  {"op":"input.pointer","action":"down","x":30,"y":40,"button":"left"},
  {"op":"input.pointer","action":"up","button":"left"},
  {"op":"input.text","text":"hi"}]}}
```

The engine keeps one queue for the pointer and one for the keyboard; the
session keeps a connection's order between them by waiting for one
device's events before sending the other's. Pointer and wheel events now go
through CEF's own input (`SendMouse*Event`) instead of a DevTools call that
waited for the renderer: with requests each event took a frame (8.3 ms at
120 Hz) once two came within one frame. Measured below.

**Wheel phases.** `input.wheel` takes `precise` (true for a trackpad's
pixel deltas, `NSEvent.hasPreciseScrollingDeltas`), `phase`
(`mayBegin|began|changed|ended|cancelled`, `NSEvent.phase`) and `momentum`
(`began|changed|ended`, `NSEvent.momentumPhase`). Send momentum events as
they come: they are the inertia. Deltas are CSS pixels, positive down and
right, fractional allowed: the engine carries what CEF can't take (it takes
whole pixels) to the next event, and a gesture's start or end drops it.
CEF's input API has no field for a phase, so Chromium does not see them: it
adds its own phases (a gesture ends after a pause) and does not rubber-band
from them. That needs a CEF change.

**Leaving the view and modifiers.** `input.pointer {view, action:"leave"}`
(capability `input.pointer.leave`) says the pointer left the view: Chromium
ends hover where it last was and the page gets `mouseleave`. `input.pointer`
and `input.wheel` take `modifiers`, the DOM names of the modifier keys held
(`Shift`, `Control`, `Alt`, `Meta`; capability `input.modifiers`). The event
uses them instead of the keys sent with `input.key`, and a modifier key the
engine holds that the event says is up is let go: its key-up was lost, as
when the person switched apps with Cmd held.

**`view.screen`** `{view, screen:{x,y,width,height}|null,
available?:{x,y,width,height}, position?:{x,y}}` says which display the view is
on, the part of it that is free, and where the view's top left corner is, in
the display's CSS pixels. The page has them as `window.screen`, `screenX` and
`screenY`; the free part bounds the popups it opens, but Chromium gives the
page the whole display as `availWidth` and `availHeight`. `null`, a detach or
the host's leaving makes the view the screen again. Host only.

**`view.zoom`** `{view, command?:"in"|"out"|"reset"}` or `{view, factor}`
(0.25 to 5) sets the page zoom, Chrome's ⌘+, ⌘− and ⌘0 steps or a factor (a
pinch, sent as the gesture goes); with neither it reads it. Reply
`{factor}`. Zoom relays out the page, as Chrome's does; it is not a pinch's
visual zoom. Chromium may keep it per site in the profile, as Chrome does.

**Find in page.** `find.start {view, text, matchCase?, forward?}` highlights
every match and selects the first; `find.next {view}` and
`find.previous {view}` move the selection; `find.stop {view, clear?}` ends
it, leaving the selection on the active match unless `clear`. Each replies
`{}`; results come as `view.find {view, text, matches, active, final,
rect:[x,y,width,height]}` events, several per search as Chromium counts,
the last with `final:true`. `active` is 1-based, 0 for none. Results name
their `text`, so a late one from the previous search can be told apart.

**Native menus.** `view.attach` with `menus:true` (reply `menus:true`) sends
the page's menus to the host as events instead of nothing (a context menu)
or a popup drawn into the frame (a `<select>`):

```json
{"type":"view.menu","view":4,"menu":7,"state":"opened","kind":"context","x":150,"y":85,
 "items":[{"type":"command","id":110,"label":"Copy","enabled":true},{"type":"separator"},
          {"type":"submenu","id":200,"label":"…","enabled":true,"items":[…]}],
 "context":{"editable":true,"selection":"hello","link":"https://…","source":"https://…",
            "media":"image","title":"…","page":"https://…","frame":"https://…","misspelled":"…"}}
{"type":"view.menu","view":4,"menu":8,"state":"opened","kind":"select","x":20,"y":20,"width":200,"height":30,
 "items":[{"type":"command","id":0,"label":"alpha","enabled":true,"checked":true},
          {"type":"header","label":"More"},{"type":"command","id":2,"label":"gamma","enabled":true,"checked":false}]}
```

Item types are `command`, `check`, `radio` (with `group`), `separator`,
`submenu` (with `items`) and, for a select's `<optgroup>`, `header`.
Coordinates are the view's CSS pixels: a context menu's point, a select's
rectangle. Answer with `menu.answer {view, menu, item?}`: the chosen
item's `id`, or no `item` to dismiss. A menu answered, replaced or closed
is `menu_closed`. The engine may close a menu itself (the page closed, a
new menu opened) with `view.menu {view, menu, state:"closed", reason}`.

A context menu's items are Chromium's for what was clicked, without the
developer ones; the engine runs the chosen one (Copy, Paste, Select All…).
Items the host adds itself (open a link in a new tab, look up) use the
`context` fields and are not answered. A select's items are its options,
`id` the option's index; answering selects it and fires `input` and
`change`, which the page sees as scripted (`isTrusted` false). Chromium's
own popup is closed as soon as the options are read. A select in a
cross-origin frame can't be read and keeps its drawn popup.

**Measured** (M-series Mac, a 1280x800 view at 120 fps, two rounds;
`native/client/tools/native_input_bench.py`). Before is the same engine
with the previous session: requests only, pointer and wheel through
DevTools.

| Pointer moves | Host waits per event, p50 / p99 | Send to the page's handler, p50 / p99 | 1000 moves in a burst reach the page in |
| --- | --- | --- | --- |
| Before: requests, 120 Hz | 0.18–0.19 / 0.77–0.86 ms | 0.13–0.15 / 0.58–0.63 ms | – |
| Before: requests, burst | 8.25 / 12.2–12.6 ms | 7.8–8.0 / 10.4–10.8 ms | 8.32 s |
| Requests, 120 Hz | 0.14–0.15 / 0.51–0.79 ms | 0.08–0.11 / 0.58–0.81 ms | – |
| Requests, burst | 0.11 / 0.35–0.41 ms | 0.25–0.26 / 0.80 ms | 136–138 ms |
| Notifications, 120 Hz | 0.007–0.008 / 0.02–0.04 ms | 0.08–0.76 / 0.70–1.39 ms | – |
| Notifications, burst | 0.024 / 0.09–0.11 ms | 20 / 35 ms (queued behind the burst) | 81–88 ms |
| `input.batch` of 100, burst | 0.00 / 0.01 ms | 5.1–5.2 / 15–16 ms | 87–88 ms |

A 100 px wheel step was fully scrolled 26 ms (p50) after it was sent
through DevTools, and 8.4–10.4 ms through CEF (8.8–9.0 ms precise); 50
wheel events of 0.4 px scroll 20 px both ways. `view.zoom` answers in
under 1 ms; a `<select>` popup reaches the host as a menu about 20 ms after
the click.

### Remote-layer views (macOS)

A host can show a tab through the page's own Core Animation output instead
of frames copied out of the engine. The engine keeps the page in a native
window of its own that is never on screen and shares the window's layers
with the host as a remote `CAContext`. The host shows that context with a
`CALayerHost`. No pixels cross a process boundary: the window server
composites the page's layers into the host's window. Measured below against
the BGRA sink, this halves input-to-visible latency and lets the page run at
the display's own rate.

`hello` lists `view.remoteLayer` to a host when the engine has it: SuiteCut's
own engine on macOS with host events, outside Chrome window mode. Agents
never see it.

**A windowed tab from the start.** CEF fixes windowed or offscreen when it
makes a browser, so a tab shown this way is opened as one:

```json
{"v":1,"id":3,"op":"tabs.open","params":{"url":"https://example.com/","sink":"remote-layer"}}
```

Only a host may pass `sink`; its only value is `"remote-layer"`. The tab's
JSON says `"sink":"remote-layer"`. Popups it opens are remote-layer tabs too.
Agents work on such a tab as on any other (their `pages` tool has no way to
open one). A remote-layer tab has no mach-bootstrap view, and an offscreen
tab no remote-layer view: both are `unsupported`.

**Attach, place, show, detach.**

| Op | Params | Result |
| -- | ------ | ------ |
| `view.attach` | `page`, `sink:"remote-layer"` (or `{kind:"remote-layer"}`), `screenRect`, `scale?`, `visible?` (default true), `menus?`, `replace?` | `{view, sink, contextId, width, height, scale, engine:{pid}, menus?}` |
| `view.place` | `view`, `screenRect` | `{width, height, scale}` |
| `view.resize` | `view`, `screenRect` (a remote-layer view's resize is a place) | `{width, height, scale}` |
| `view.visible` | `view`, `visible` | `{visible}` |
| `view.detach` | `view` | `{detached:true}` |

`screenRect` is `{x, y, width, height}`: the host view's rectangle in
Cocoa's global screen points, origin at the bottom left of the primary
display, y up, as `-[NSWindow convertRectToScreen:]` gives it. The page's
CSS size is the rectangle's size, and it renders at the backing scale of the
screen the rectangle is on; replies give the size and scale. `scale` is
checked (0.25 to 8) but a windowed page can only render at its window's
backing scale, so the reply's `scale` is the one that applies. A context
that emulates a device keeps its own scale, as for other views.

A host's duties:

```objc
NSRect inWindow = [view convertRect:view.bounds toView:nil];
NSRect screenRect = [view.window convertRectToScreen:inWindow];
// view.attach {page, sink:"remote-layer", screenRect} -> {contextId, ...}
CALayerHost* layer = [NSClassFromString(@"CALayerHost") layer];  // private QuartzCore
layer.contextId = (uint32_t)contextId;
layer.anchorPoint = CGPointZero;
layer.frame = view.bounds;  // in a geometry-flipped layer
[view.layer addSublayer:layer];
```

- Send `view.place` whenever the rectangle changes on screen: the window
  moved or resized (`NSWindowDidMoveNotification`,
  `NSWindowDidResizeNotification`), the view's frame changed, or the window
  changed screens or backing scale
  (`NSWindowDidChangeBackingPropertiesNotification`). The engine keeps its
  window's frame there: the page's native popups open over the host's view,
  and the page renders at that screen's scale.
- Send `view.visible false` while the host doesn't show the page (window
  miniaturised, tab in the background, view off screen), and `true` again
  when it does. Hidden, the layer goes blank, the page loses focus and, once
  nothing else needs it (an agent call, a recording), stops drawing and runs
  no `requestAnimationFrame`, like a background tab.
- Forward input as for any view. Pointer events go through CEF. Keys, text,
  wheel and IME composition go in as native `NSEvent`s and
  `NSTextInputClient` calls, so they behave as a person's would in a
  window: wheel `phase` and `momentum` travel on the native event, as a
  trackpad's do, and `input.ime.*` composes in place.

`contextId` is a bearer capability: any process in the user's login session
that knows it can display the page (not interact with it). The session gives
it only to the host that attached the view, in the `view.attach` reply; it
is in no tab JSON, event or agent reply. `view.detach` (and closing the
tab) revokes it: the engine drops its context and the id shows nothing from
then on. A new attach gets a new id.

The id stays the same while the page's own compositor changes underneath.
The engine's context wraps Chromium's: after a cross-site navigation (a new
renderer), a GPU process crash, or the page shown again after hiding,
Chromium makes a new context and the engine points its inner host at it
within one 20 ms poll (a GPU process crash: about a second, while Chromium
restarts it). The host does nothing.

**Menus.** Two ways, as the host chooses at `view.attach`:

- `menus:true`: the page's context menus and `<select>` popups come as
  `view.menu` events and are answered with `menu.answer`, as for other views.
  A windowed page's `<select>` would open Chromium's own `NSMenu`: the
  engine holds that menu back while it reads the select as it does a drawn
  popup, then drops it (Chromium sees it dismissed) and sends the event, so
  no native menu shows. A select it can't read (in a cross-origin frame)
  gets its native menu, for the host's input only (as below).
- Without `menus`: native menus over the host's view, in the engine process,
  which a person uses directly. A context menu is the engine's own `NSMenu`
  from Chromium's items (without the developer ones), at the press the host
  forwarded; CEF's menu runner would open it at the system pointer instead,
  wherever that is. A `<select>` opens Chromium's own menu at the select.
  A native menu takes the person's pointer and keyboard until it closes, so
  it opens only for the host's input (a press or key in the last 1.5 s):
  an agent's right click or click on a select opens none.

Either way, a native menu open when the host hides or detaches its view, or
closes its tab, closes with it; another tab's menu stays open. A menu never
opens over a view the host hid since the press.

Measured on the same Mac, from sending the press (p50 of two runs): a
`view.menu` event for a context menu in 2.9–3.6 ms (2.9–3.4 ms through an
offscreen view) and for a select in 4.0–4.6 ms (13.6 ms offscreen, where the
popup is drawn first); a native context menu on screen in 36–44 ms and a
native `<select>` menu in 38–100 ms. A bare `NSMenu` takes AppKit 17–35 ms to reach
the screen on this machine (60–70 ms for a process's first), so native menus
are at AppKit's floor; `menus:true` is the fast path.

**Screenshots, recordings and frame streams.** `view.screenshot` and agent
screenshots use DevTools capture, as for every page, and work on a
remote-layer tab. Recordings, live streams and frame subscriptions on a
remote-layer tab use DevTools' screencast, as in Chrome window mode: about
30 JPEG frames a second, only while one of them runs. Faster recording from
the page's own frames is a follow-up.

**How the engine does it.** `native/browser/app/layer_window.h`,
`page/layer_view.cc`.

- The page is a CEF Alloy windowed browser
  (`CefWindowInfo::SetAsChild`, `CEF_RUNTIME_STYLE_ALLOY`) in a borderless
  window that is never ordered in. Its frame is kept on `screenRect`. A
  window ordered back off screen and moved came up blank after a cross-site
  navigation; ordered out, it never did.
- The engine runs with the Prohibited activation policy, which can own no
  windows; the first remote-layer tab switches it to Accessory (no Dock
  icon, not in the app switcher).
- The window says it is key while the page is shown, so the page has focus
  without the engine taking focus from the host.
- CEF's `SendKeyEvent` and `SendMouseWheelEvent` reach nothing in a window
  that isn't really key. Keys become `keyDown:`/`keyUp:`/`flagsChanged:`
  `NSEvent`s sent to `RenderWidgetHostViewCocoa`, the wheel a
  `CGEventCreateScrollWheelEvent2` event carrying phase, momentum and
  precise deltas, text and IME `insertText:` and `setMarkedText:`.
- CEF closes a windowed browser by sending its window `performClose:`; the
  engine's window takes the browser's view out instead, which ends it.
- A native menu tracks in a loop of its own, which a page's close would wait
  behind (and CEF's dismissal of a context menu can outlive its browser): the
  engine closes native menus first when a layer page closes or is hidden.

**Measured** (Apple M4, 16 GB, 144 Hz 1080p display at scale 1, an 800x600 view,
`native/client/tools/remote_layer_bench.mm`, the session in between as a host
uses it; two rounds). Latency is from sending `input.batch` to
ScreenCaptureKit's display time of the first frame of the host's window
showing the change (60 inputs a run); fps runs a 10 s CSS animation plus a
`requestAnimationFrame` counter.

| | Remote layer | BGRA view, 120 fps |
| --- | --- | --- |
| Click to visible, p50 / p90 | 13.1–13.2 / 20.5–20.6 ms | 24.7–35.5 / 54–79 ms |
| Key to visible, p50 / p90 | 11.8–12.5 / 19.0–20.8 ms | 20.4–23.3 / 29.5–37.8 ms |
| Page rAF rate | 144 (the display's) | 120 (the view's `fps`) |
| Frames the host got | – (the window server composites) | 118.4–118.5/s |
| Engine CPU, all processes | 35–39% | 33–50% |
| Engine CPU per page frame | 2.5–2.7 ms | 2.8–4.1 ms |
| Host CPU | 5.4–5.7% | 5.6–9.1% |
| GPU utilisation (whole machine) | 51–55% | 53–58% |

Latency falls by about half and is steadier: the page's own compositor
draws into the layer the window server shows, with no paint callback, copy,
Mach message or host-side `contents` swap in between. The page runs at the
display's rate for about the engine CPU the BGRA view uses at 120, so less
per frame; the GPU does about the same work. Mach numbers vary more between
rounds (the copy waits on CEF's paint thread).

Limitations and follow-ups:

- `CALayerHost` and `CAContext` are private QuartzCore API, as Chromium uses
  them; the host needs `CALayerHost` too.
- Accessibility: the page's AX tree is in the engine's window, which isn't
  on screen; VoiceOver doesn't reach it through the host.
- IME: compositions come from the host's `input.ime.*`; the engine's window
  never gets the system's input method itself, so the candidate window is the
  host's to place.
- Native menus (without `menus`) take AppKit's 17–35 ms, and a process's
  first 60–70 ms, to show.
- Recordings and streams on a remote-layer tab run at the screencast's rate.
- Windows and Linux have no remote-layer sink.

### CEF 156 accelerated paint

`cef_types_win.h`, `cef_render_handler.h`):

- **Linux.** `cef_accelerated_paint_info_t` has
  `planes[kAcceleratedPaintMaxPlanes]` (4). Each plane has `stride`,
  `offset`, `size` and `fd` (usually a dmabuf). The struct also has
  `plane_count`, a `uint64_t modifier`, `format` (`cef_color_type_t`: RGBA or
  BGRA 8888) and `extra`. The `shared_texture_enabled` doc in the same
  header still says shared textures are "currently only supported on
  Windows". A run on Linux shows 156 does
  try: it allocates GBM buffers, and without a render node it delivers no
  frames at all.
- **Windows.** `shared_texture_handle` is a `HANDLE`, opened with D3D11
  `OpenSharedResource1` or D3D12 `OpenSharedHandle`, and has no keyed mutex.
- **All platforms.** The handle or fds "cannot be cached and cannot be
  accessed outside of this callback"; the client must copy into a texture it
  owns. Resources return to a pool when the callback returns.

The engine's ready packet already reports `cefVersion` and a capability
dictionary including `surfaceOutput`. The session
protocol reports neither.

## Part 2: The session protocol and embed API

### Session service notes

- **Where.** `native/client/session/` inside the client CMake project: `host.cpp` (tabs, control,
  events, grants), `protocol.cpp` (both protocols), `main.cpp` (the CLI) and
  `control_session.cpp` (the socket, also used by `suitecut-native-control`).
- **Protocol 0 is unchanged.** It keeps claiming a tab after the agent
  call, and `watch` keeps waking on the session-wide counter. Only
  protocol 1 claims before the call.
- **Rule 9 holds.** Each owner has its own `AgentDriver` and
  `SimpleAgent` over the shared `Browser`, so different owners' calls run
  in parallel, protocol 0 included.
- **`hello`.** The reply's `runtime` has only `cef`, and `engine` only
  `pid`. `pidVersion` waits until the engine reports one.
- **Grants.** `--grants required` applies to agents: a host is the same
  user's app and needs no grant. `session.grant` defaults to `["core"]`.
- **Code mode.** `code` is a tool like the others: `agent.call` with
  `tool:"code"` and `arguments:{code, timeoutMs?}` runs a script that calls
  the caller's own tools as `await browser.NAME(args)` on that tab, and
  returns `{ok, result, logs, calls, durationMs}` as the tool's result
  (see [code mode](../../native/client/README.md#code-mode)). Every
  connection with tools has it, whatever its grant's groups, and a script
  reaches no tool the grant leaves out; `pages`, `events` and `profiles` stay
  the session's. `agent.catalog` lists `code` last, its description carrying
  the caller's tools as a TypeScript API, and `hello` lists `agent.code`.
  Each call of a script asks again whose tab it is: once a person has taken
  the tab, the script's next call is refused and the run ends, with
  `controlLost` on the reply. A script holds its owner's call lock for the
  whole run. `--code off` leaves the tool out; protocol 0 has it as
  `request.tool:"code"`.
- **Recording helpers.** The `recording` tool uses the `ffmpeg` and `ffprobe`
  beside `suitecut-session` when they are there, else `--ffmpeg FILE` and
  `--ffprobe FILE`, else `/usr/bin`; a call's own `ffmpegPath` wins.
- **Results.** `agent.call` returns `{result, generation, controlLost?}`.
  `agent.catalog` returns `{tools}`. `view.attach` takes
  `sink:{kind:"mach-bootstrap", name}` and returns
  `{view, engine:{pid}, scale, fps, format}`. `view.resize` returns
  `{width, height, scale}`.
- **Input.** Modifiers are the keys the host holds down with `input.key`,
  as the engine already tracks them, unless an `input.pointer` or
  `input.wheel` names them in `modifiers` (capability `input.modifiers`).
  `input.key` has no `modifiers` field. A pointer press or wheel with `x` and
  `y` moves there first.
- **Events.** A `tab.changed` carries the tab as it is when read, with its
  title read then. Several changes to one tab in one reply arrive as one.
  Cursors start at 1, and 0 always means a first read.
- **`--allow-schemes`** applies to tab opens and a person's navigations.
  The agents' `navigate` tool is not checked yet.
- **`_session_close`.** The socket layer answers protocol 0's
  `_session_status` and `_session_close` only on a connection that has not
  spoken protocol 1, so an agent's protocol 1 connection cannot get round
  the host-only `session.close` that way. Any other same-user client can
  still send it, whatever the protocol flags, because the CLI's `status`
  and `close` use it. See "Open items".
- **Pages the engine closed** leave the owner's agent driver on its next
  call, and the driver no longer caps how many pages it holds.

### The embed header (`embed.h`)

`suitecut/embed.h` speaks protocol 1 to `suitecut-session`. It is installed beside
`client.h` in the same `SuiteCut::Client` library; `client.h` and `SC_ABI_VERSION`
are unchanged. The code is in `native/client/src/embed/`: `embed.cpp` is portable,
and `embed_apple.cpp` holds the frame receiver and the signature check.

- **Runtime.**
  - `sc_runtime_inspect` takes a `.app` (programs in `Contents/MacOS`) or a
    directory holding `suitecut-browser` and `suitecut-session`.
  - It checks the code signature first: the bundle with its nested code, or
    each program. Then it runs `suitecut-session --version --json`.
  - A service that does not answer is protocol 0. A range that does not
    overlap the caller's `protocol_min`..`protocol_max` is `SC_UNSUPPORTED`.
  - `sc_runtime_info` carries the service version, its protocol range, the
    protocol chosen, whether the signature was checked, and both paths.
- **Session.**
  - There is no `SC_SESSION_ALLOW_PROTOCOL_0` and no `max_message_bytes`:
    `embed.h` speaks protocol 1 only.
  - `SC_SESSION_START` runs the service's `start` with the session's name,
    directory, profile, and optional scale and idle time.
  - `sc_session_describe` returns the `hello` reply as JSON.
  - `sc_session_grant` takes a comma-separated tool list (NULL is `core`)
    and a lifetime. `sc_session_revoke` was added.
  - `sc_session_close` is idempotent. With `shutdown` it sends
    `session.close`, which only a host may do. Calls after it return
    `SC_CLOSED`.
  - The socket path, `directory/name.sock`, must fit in `sun_path`: at most
    103 bytes on macOS and 107 on Linux. `sc_session_open` refuses a longer
    one with `SC_INVALID_ARGUMENT`, naming its length and the limit, before
    it starts anything. A host keeps `directory` short; the sample uses
    `/tmp/suitecut-sample-<uid>`.
- **Tabs.**
  - `sc_tab` carries `page`, `control` and `generation`. URLs and titles
    come from `sc_tab_list`'s JSON.
  - `sc_tab_screenshot` writes a PNG to an absolute path (`view.screenshot`
    with `to:{file}`).
- **Views.**
  - The sinks are `SC_SINK_LIBRARY` and `SC_SINK_MACH_BOOTSTRAP`.
  - A NULL sink gives a view for input and resizing only, with no frames.
  - `sc_frame.surface` is an `IOSurfaceRef`. The frame owns it, with its
    use count raised, until `sc_frame_release`.
  - The library keeps only the newest waiting frame, and releases the ones
    it replaces.
  - Its receiver drops frames from any process but the engine's, by the pid
    in `hello`. The pid version waits until the engine reports one.
  - Off macOS, frame sinks return `SC_UNSUPPORTED`. A NULL-sink view works
    everywhere.
- **Input.**
  - There is no `code`. A pointer or wheel event's `modifiers` names the
    keys held (`SC_MODIFIER_*`, from the app's own event); the init
    functions set `SC_MODIFIERS_FROM_KEYS`, the keys sent with
    `sc_view_key`. Named modifiers are better: a modifier whose key-up the
    app never saw (Cmd held while switching apps) is let go, instead of
    turning every later click into a Cmd-click.
  - `SC_POINTER_LEAVE` ends hover (`mouseleave`) when the pointer leaves the
    view.
  - `sc_wheel_event` carries a trackpad's `precise` deltas and its `phase`
    and `momentum` (`input.wheel.phase`).
  - There is no per-view scale. Coordinates are CSS pixels.
- **Menus, find and zoom.** `sc_view_options.menus` attaches a view whose
  context menus and `<select>` popups come as `SC_EVENT_VIEW_MENU`, answered
  with `sc_view_menu_answer`. `sc_view_find` and `SC_EVENT_VIEW_FIND` are find
  in page; `sc_view_zoom` is page zoom. They are the protocol's `view.menu`,
  `menu.answer`, `find.*` and `view.zoom`.
- **Screen and popups.** `sc_view_set_screen` is the protocol's `view.screen`.
  A tab a page opened has `popup` in `sc_tab_list`: `disposition`, `userGesture`
  and the `x`, `y`, `width` and `height` its page gave, for an app that shows
  popups as windows of their own.
- **Structs that grew.** `sc_view_options.menus`, `sc_pointer_event.modifiers`
  and the wheel's `precise`, `phase`, `momentum` and `modifiers` were added
  after the first release, at the end of their structs. Their `struct_size`
  may be the size with them or the first release's, and fields past it are not
  read, so an app built with the first header still works; the ABI version
  stays 1. Every other struct's size must still match exactly.
- **Events.** The kinds are `OTHER` 0, `TAB_CHANGED` 1, `TAB_CLOSED` 2,
  `RESYNC` 3 and `ENGINE_EXITED` 4, then the host events, prompts,
  `VIEW_MENU` 11 and `VIEW_FIND` 12. Types the library does not know come as
  `OTHER`, with their JSON.
- **Not in `embed.h`:** `sc_view_set_focus`, `view.visible`, `view.scale`
  and `input.batch`.
- **Connections.**
  - Requests use a pool: a call takes an idle connection or opens one, so
    calls from several threads do not wait for each other.
  - Events have their own connection, and each view has its own for input.
  - A pointer move coalesces with the next one while another input is still
    on its way.

Two checks need a runtime and are opt-in:

- **`suitecut-native-cef_embed_frames`** (`native/client/tests/integration`,
  macOS only). Configure with `-DSUITECUT_EMBED_RUNTIME=/path/to/SuiteCut.app`
  and run `ctest -L embed-frames`; `SUITECUT_EMBED_SIGNING_REQUIREMENT` adds a
  signature check. It starts session `embed-frames` with a short `mkdtemp`
  folder and a fresh profile, removes both, and writes `results.json` in the
  `tests/cef` evidence shape. Against a copy of the signed CEF 156 runtime it checks:
  - frames at the view's size times 2, `420f`, two planes, and in use until
    released;
  - page content by luma: 200 and 32 for the two grey pages, both exact;
  - a held frame kept its content and was not sent again while about 64
    frames a second arrived;
  - frames at the new size after a resize, and none in the 3 s after
    detach;
  - frames again after a new attach;
  - the engine exiting when the session closed.

  It is not in `tests/cef/manifests/cpp.json`, because those cases have no
  platform field and the full suite also runs on Linux.
- **`scripts/verify-embed-sample-macos.py`**. It drives the sample against a
  fixed local page with its own session name, short folder and profile,
  clicking and typing. It checks a clean exit: exit 0, no process left with
  the profile, and the socket removed. It then checks four probe points:
  the click, the text, the page's script and the background. Last, it
  compares the snapshot with
  `native/client/examples/embed-macos/reference/snapshot.png`:
  - **Tolerance:** both images are scaled to CSS size, and at most 0.5% of
    pixels may differ by more than 40 of 255 in any channel.
  - **Regenerating:** run with `--update-reference` on a Mac whose run you
    have checked. The probes must pass before the reference is replaced.
    Commit it with the macOS and runtime versions.
  - **Results:** two runs against the reference had 0 differing pixels. A
    negative control against a different page's snapshot failed, with 18.5%
    differing.

### Host events, prompts and IME

Host events and prompts keep protocol 0 and the ABI: `SC_EMBED_ABI_VERSION` is
still 1, and `embed.h` only gained names.

- **Engine switch.** The engine sends host events only when launched with
  `--suitecut-host-events=1` (`page/host_events.cc`). `suitecut-session`
  passes it through a new `LaunchOptions::host_events`. Other clients never
  see the new `host` packet type, so their decoders, which refuse unknown
  types, keep working. The engine's `ready` packet says `hostEvents:true`
  only then, because other clients' decoders refuse unknown types.
- **1. Loading.** `OnLoadingStateChange` and `OnLoadingProgressChange`
  become `tab.loading {page, loading, progress, canGoBack, canGoForward}`.
  `tabs.stop` (host, `sc_tab_stop`) calls `StopLoad`. Like a navigation, it
  takes the tab for the person. `OnTitleChange` becomes
  `tab.title {page, title}`: the engine's title, which is the URL for a page
  without one. `tabs.list` still reads `document.title`, as protocol 0 always
  has. With host events, a protocol 1 `Tab` adds `loading`, `canGoBack` and
  `canGoForward`.
- **2. Dialogs.** A connection whose `hello` lists `capabilities:["prompts"]`
  (`SC_SESSION_PROMPTS`) makes the session hold its owner's dialogs. It
  subscribes each of the owner's pages, and popups as they open, to the
  engine's existing dialog controls.
  - A held dialog is `prompt.opened {prompt:{id, page, kind:"dialog",
    dialog, message, defaultValue, url, deadlineMs:30000}}`. Its id is
    `dialog:PAGE:N`.
  - `prompt.answer {prompt, accept, text?}` answers it
    (`sc_prompt_answer_dialog`). A host may answer any of its owner's
    prompts, and an agent only on a tab it holds. Answering does not change
    control. A prompt dialog answered without text keeps its default.
  - `prompt.closed {prompt, page, outcome}` follows. The outcome is
    `accepted`, `dismissed`, `timeout` (the engine's 30 s deadline) or
    `closed` (a navigation ended it, or its page closed). Under the switch,
    `OnResetDialogState` reports each dialog it drops closed, with
    `reason:"reset"`.
  - A page showing a dialog is blocked in it, so a navigation would wait
    for the dialog's deadline. A host's `tabs.navigate` therefore first
    dismisses the page's held alerts, confirms and prompts, reported
    `closed`. A `beforeunload` is left for the person, since it asks about
    that navigation.
  - When the owner's last such connection closes, what it held is
    `dismissed`, and its pages go back to the engine's default answers.
    While none is connected, nothing changes from before.
  - An agent connection may also list `prompts`, to answer dialogs on the
    tabs it drives.
- **3. Popups.** A popup's `Tab` now carries `opener`, on protocol 1 only,
  and its `tab.changed` is the new-window event. With the capability
  `tab.popup` the `Tab` also carries `popup`: the window's `disposition`,
  `userGesture`, and the `x`, `y`, `width` and `height` the page gave.
- **4. Cursor.** `OnCursorChange` becomes `view.cursor {view, cursor}` with
  a CSS cursor name. `custom` adds the hotspot and size but not the image
  yet. Under the switch the engine returns true, so CEF does not set a
  native cursor of its own.
- **5. File choosers, downloads, permissions, HTTP auth and client
  certificates.** See "Prompts that go to the
  person" below.
- **6. IME and edit commands.**
  - `input.ime.set {view, text, selection?, replacement?}`,
    `input.ime.commit {view, text, replacement?}` and
    `input.ime.cancel {view}` call CEF's `Ime*` methods. Ranges are UTF-16
    `[start, end]`.
  - `OnImeCompositionRangeChanged` becomes
    `view.ime {view, range, bounds:[[x, y, w, h]...]}`, for placing the
    candidate window.
  - `input.edit {view, command}` runs `copy`, `cut`, `paste`, `undo`,
    `redo`, `selectAll` or `delete` on the focused frame.
  - IME set and commit, and every edit but `copy`, take the tab.
  - In `embed.h` they are `sc_view_ime_set`, `sc_view_ime_commit`,
    `sc_view_ime_cancel` (with `sc_ime_composition`) and `sc_view_edit`
    (`sc_edit_command`). They go in order with the view's other input.
- **`hello`.** It now lists `prompts`, and with host events also
  `tabs.stop`, `tab.loading`, `tab.title`, `view.cursor`, `input.ime` and
  `input.edit`.
- **Events.** `sc_event_kind` adds `TAB_LOADING` 5, `TAB_TITLE` 6,
  `VIEW_CURSOR` 7, `VIEW_IME` 8, `PROMPT_OPENED` 9 and `PROMPT_CLOSED` 10.
  `sc_event_page` reads `view` and `prompt.page` too. When a reply merges
  several `tab.changed` for one tab, the merged one now stays where the first
  was, so a new tab comes before its loading events.
- **Protocol 0.** Its replies drop the new tab fields, and it gets no new
  events. `shared_session_test` passes unchanged.

#### Prompts that go to the person

**Rules:**

1. **Deadline.** A person's prompt is held until it is answered, its page or
   tab goes away, or the owner's last connection that listed `prompts`
   leaves. Then today's policy answers it. There is no deadline of
   SuiteCut's own. Dialogs keep the engine's 30 s.
2. **Downloads.** On a tab the agent holds, the agent's `download` policy and
   directory apply, and nobody is asked. On a person's tab or an unclaimed
   one, a prompt host is asked where to save. With no prompt host, today's
   policy applies.
3. **Permissions.** Each request is answered on its own. Nothing is
   remembered in the profile's content settings. Remembering per origin is a
   later option.
4. **HTTP auth.** A prompt host's answer wins. The agent's
   `network.credentials` apply only on tabs the agent holds. The password
   may cross the session socket in an answer. The service never logs, echoes
   or writes it to disk.

   On a tab the agent holds,
   its matching `network.credentials` answer first, and a prompt host is
   asked only when they are missing or the server rejects them. They are
   tried at most once per challenge; then the person is asked, and asked
   again while their answers are rejected. Tabs the agent does not hold
   always ask a prompt host. With no prompt host, today's policy is
   unchanged.
5. **Client certificates.** `prompt.opened` lists the certificates, and the
   answer is `{index}` or `{cancel:true}`.
6. **File choosers.** The answer is `{paths:[ABS]}`. The service checks each
   path before it reaches the engine.

**Implementation**, under `--suitecut-host-events=1`, on protocol 1 and
`embed.h`. The ABI is still 1, protocol 0 is unchanged, and without the
switch nothing changes.

- **The engine holds the callbacks.** `SuiteCutPersonPrompts`
  (`native/browser/input/person_prompts.h`, `page/person_prompts.cc`) keeps each
  held CEF callback with its answer, today's policy and a cancel. The
  session turns it on per page with `{"command":"host","action":"prompts",
  "enabled":true}`, while its owner has a host connection that listed
  `prompts`. It reports `{"event":"prompt","id","kind","state":"opened",...}`
  and later `"state":"closed"` with `reason` `answered`, `policy` (today's
  policy answered it) or `reset`. An answer's contents never go into an
  event.
- **Which requests are held**, and today's policy for each, used when no
  host is connected, when the last one leaves, and for `{"policy":true}`:

  | Kind | Held when | `prompt.opened` adds | Answer | Policy |
  |---|---|---|---|---|
  | `file` | `OnFileDialog`, unless the agent's file chooser tool is waiting for it | `mode` (`open`, `openMultiple`, `openFolder`, `save`), `title`, `defaultPath`, `accept` | `{paths:[ABS]}` or `{cancel:true}` | cancel, as today with nothing pending |
  | `permission` | `OnShowPermissionPrompt` and `OnRequestMediaAccessPermission`, only for what the context would not allow | `origin`, `permissions` (Chromium's names, or `microphone`, `camera`, `display-audio`, `display`) | `{accept:true\|false}` (all or none) or `{cancel:true}` | the context's allowed set |
  | `auth` | `Fetch.authRequired` (the engine's Fetch handler sees every challenge on a page) or `GetAuthCredentials` where Fetch does not handle auth; on a tab the agent does not hold, or without matching agent credentials, or after they were rejected | `url`, `host`, `port`, `realm`, `scheme`, `proxy` | `{username, password}` or `{cancel:true}` | the agent's `network.credentials` if they match, else cancel |
  | `certificate` | `OnSelectClientCertificate` with at least one certificate | `host`, `port`, `proxy`, `certificates:[{index, subject, issuer, validFrom, expires}]` (Unix ms) | `{index}` or `{cancel:true}` | `Select(nullptr)`: send none |
  | `download` | a download starts on a tab the agent does not hold, for an owner with a host | `url`, `suggestedName`, `mimeType`, `totalBytes?` | `{path:ABS}` or `{cancel:true}` | it stays where today's policy saved it |

- **Ids** are `KIND:PAGE:N`. `prompt.closed {prompt, page, outcome}` says
  `accepted`, `dismissed` (today's policy answered it, or the host left),
  `closed` (a navigation or the page's end dropped it), or for downloads
  `failed` with `error`. A download's `accepted` adds the saved `path`.
- **Only a host answers.** An agent connection answering a person's prompt
  gets `forbidden`. A second answer gets `prompt_gone`. An answer that does
  not fit the kind gets `invalid_request`, and the prompt stays.
- **Paths are checked first.** Each chooser path must be absolute and exist.
  It must be a readable regular file, or a directory for `openFolder`. A
  `save` or `download` path must not be a directory, and its directory must
  be writable. Otherwise the answer is refused with `invalid_path`, and the
  message names the bad path. The prompt stays open.
- **Downloads.** Today's policy has already started the file into the
  profile's download directory when the prompt opens. An answer with `path`
  has the engine copy it there once it completes, on a thread of its own.
  The engine refuses a command whose wait is over 120 s, so the session
  repeats the read-only `download` `path` wait until the file settles, and
  then sends `saveAs` once. `{cancel:true}` cancels the download.
- **HTTP auth on an agent's tab.** When the agent holds the tab and its
  `network.credentials` match, the session answers `{policy:true}` itself,
  so no prompt reaches the host. The engine
  (`SuiteCutAgentAuthTries`) remembers that try by proxy, host, port,
  scheme and realm. The same challenge again before a main-frame document
  commits means the server rejected them, so the engine reports it without
  `agentCredentials` and the person is asked. The record clears at the main
  frame's load start. A subresource that asks again for a realm that already
    succeeded on the page goes to the person too.
- **HTTP auth through Fetch.** On the real engine the challenge reaches the
  engine's Fetch handler, not CEF's `GetAuthCredentials`, and Fetch's
  `Default` answer does not fall back to it. So while
  prompts are on, the Fetch provider answers `Ask`. The handler then holds
  the challenge for the person (`Source::FetchAuthPrompt`, through the same
  `AuthPrompt` as `GetAuthCredentials`) and answers `Fetch.continueWithAuth`
  when they do. A person's answers have no cap and no deadline; the
  handler's existing three tries and 30 s still apply to today's answers.
  A proxy with credentials configured gets them at once.
- **A navigation** drops the document's file choosers and media requests,
  reported `closed`. The engine does this at the main frame's load start,
  since Chromium resets dialog state only on a page that has shown a dialog. Permission prompts close when Chromium dismisses them.
- **Permissions are not remembered.** Chromium stores an accept or deny
  from its prompt as the origin's content setting, so the next request
  would not ask (seen on macOS). After a person's answer the engine puts
  the requested types back to the default for that origin. Chromium asks
  only while they are at the default, so this restores the state from
  before the prompt; an agent's grant or override would have decided
  without asking. Today's policy answers are unchanged.
  A host's `tabs.navigate` dismisses only held dialogs first, not these.
- **Secrets.** The fake engine writes `<redacted>` for a password in its
  log. The real-engine test checks that the answered password appears in no
  event, no `tabs.describe` output, and no file under the session
  directory.
- **`hello`** lists `prompts.person` when host events are on.
- **`embed.h`**: `sc_prompt_answer_files`, `sc_prompt_answer_permission`,
  `sc_prompt_answer_login`, `sc_prompt_answer_certificate`,
  `sc_prompt_answer_download` and `sc_prompt_cancel` (a dialog gets
  `accept:false`, anything else `cancel:true`).

**Known gaps:**

- **Permission prompts never reached CEF's handler** on the headless Linux
  engine. Geolocation, notifications (`denied`), MIDI sysex and
  clipboard read (`NotAllowedError`) were refused before
  `OnShowPermissionPrompt`. The camera found no device. On macOS they all
  reach it (above), so the permission path is checked there.
- **The agent's credentials** cannot be set through `embed.h`: its sessions
  give agents the `core`, `debug`, `media` and `downloads` tools, not `network`. The
  once-per-challenge rule is checked by the engine's unit test and the fake
  engine, not on a real engine.
- Client certificates were not exercised on a real engine: that needs a TLS
  server that asks for one and an NSS database with a certificate.
- A file chooser left when its host goes is cancelled. CEF's own dialog
  cannot be shown later in a headless engine.
- The sample's AppKit panels and sheets have not been opened and answered
  against an engine; its verifier only clicks, types and takes a snapshot.

**Navigation's commit: fixed under the switch.** With host events,
`tabs.open` and `tabs.navigate` send the engine `navigateFrame` with
`waitUntil:"commit"` (`page.goto`'s path). The old `navigate` command waited
for the load to end. A page whose image hangs now returns from
`sc_tab_navigate` at once while it still loads. The first navigation of a
new tab then replaces its `about:blank`, so nothing may be behind it.
Without the switch the old command stays, so protocol 0's timing and
history do not change.

### Rules for all of it

- **No limits of SuiteCut's own.** CEF and Chromium enforce theirs
  ([client ARCHITECTURE.md](../../native/client/ARCHITECTURE.md)). Where a
  peer has a limit, it declares it, and the service respects it.
- **Dispatched mutations are never replayed.** A timeout reports an unknown
  outcome, as today.
- **No callbacks.** The library never calls host code from its threads.
  Everything is polled with a timeout.

### Session protocol 1

**Framing.** Unchanged: a `u32` little-endian length and a UTF-8 JSON object.

**Messages.**

```json
{"v":1,"id":7,"op":"tabs.open","params":{"url":"https://example.com/"}}
{"v":1,"id":7,"ok":true,"result":{"page":4,"url":"about:blank","control":"agent","generation":2}}
{"v":1,"id":7,"ok":false,"error":{"code":"human_in_control","message":"…","retryable":false}}
```

- The presence of `"v"` marks protocol 1. A connection keeps the protocol of
  its first message, and a protocol 1 connection must begin with `hello`.
- `id` is the client's integer and is echoed back. A request connection has
  one request in flight, as today. Events have their own long-poll (below),
  so no message arrives unasked.

**Handshake.**

```json
{"v":1,"id":1,"op":"hello","params":{
  "protocols":[1],
  "client":{"name":"example-host","version":"1.4.0"},
  "owner":"chat-42", "role":"host", "grant":null,
  "accept":{"maxMessageBytes":8388608},
  "capabilities":["events","prompts","input.ime"]}}
```

```json
{"v":1,"id":1,"ok":true,"result":{
  "protocol":1,
  "service":{"name":"suitecut-session","version":"0.2.0"},
  "runtime":{"cef":"156.0.30+g6028375+chromium-156.0.8078.96"},
  "session":"example", "owner":"chat-42", "profile":"default", "role":"host", "tools":["core","debug"],
  "engine":{"pid":5123},
  "capabilities":["tabs","views","view.sink.mach-bootstrap","input.pointer","input.key","input.text","events","agent.call","grants","tabs.share"]}}
```

- The owner and role are bound to the connection; requests do not repeat
  them. Acting as another owner needs another connection.
- A capability is used only if both sides list it. Unknown capabilities,
  fields and event types are ignored, and an unknown error code is treated
  as `failed`.
- Adding ops, optional fields, events, error codes or capabilities does not
  change the protocol number. Removing something, or changing what it means,
  does. A service may speak several protocols.

**Detecting an old service.** A protocol 0 service answers `hello` with
`{"ok":false,"error":{"code":"invalid_owner",…}}`, because the message has
no top-level `owner`. Rule: a reply to
`hello` without `"v"` means protocol 0. The C library then fails with
`SC_UNSUPPORTED`.

**Protocol 0 compatibility.** The service accepts protocol 0 on the same
socket, unchanged, so an app that already speaks it keeps working:

- The same keys, ops, fields, replies and error codes as Part 1.
- The same CLI (`--session`, `--session-dir`, `--browser`, `--profile`,
  `--scale`, `--idle-ms`, `start|status|close`).
- The same socket path.
- The same binary name inside the bundle: `Contents/MacOS/suitecut-shared-session`
  stays as a second, identically built Mach-O beside `suitecut-session`, for
  hosts that look for that exact path.

A protocol 0 connection acts with role `host` for whatever owner each
message names, as today. Grants do not apply to it unless the service runs
with `--protocol-0 off`. Then every protocol 0 message gets
`{"ok":false,"error":{"code":"protocol_unsupported","message":"…"}}`, which
a protocol 0 host reports as a failure.

Protocol 0 keeps today's behaviour: an agent call takes an `unclaimed` tab
after it has run, and `watch` wakes on any owner's change. Protocol 1
connections get the stricter rules below.

**Roles and grants.**

| Role | May |
| ---- | --- |
| `host` | everything for its owner: tabs, views, input, take and release, answering prompts, agent calls. `session.close` and `session.grant`. |
| `agent` | agent calls, `tabs.list`, `tabs.open` (always as `agent`), `tabs.close` and `tabs.release` of tabs it controls, events. No views, no input, no `session.close`. Only the tool groups in its grant. |

- `session.grant {owner, role:"agent", tools:["core"], ttlMs?}` returns an
  opaque random token (32 bytes, hex). A host may grant only its own owner.
  `session.revoke {grant}` withdraws one.
- With `--grants required`, an agent's `hello` without a valid grant gets
  `not_granted`; a host needs none. With `--grants optional` (the default
  while protocol 0 is served), a same-user client without a grant is
  whichever role it asks for.
- Grants are about scope: one owner, chosen tools. They are not a defence
  against malware running as the same user, which can read the profile
  anyway.
- A host whose UI process and agent process cannot talk to each other directly
  must mint the grant through the library, or run with `--grants optional`.

**An agent's files.** Tool groups say what an agent may do, not which files
it may touch, so the session also keeps every agent's files in one directory,
the files root: `NAME.files` beside the socket, or `--files-root DIR` (made
mode 0700 if missing). It answers a page that prompt-injects an agent into
uploading `~/.ssh/id_rsa` or saving a download over `~/.zshrc`. For a
connection with role `agent` (one that asked for it, or holds a grant), each
file an `agent.call` or `view.screenshot` names is checked before the engine
sees it:

- a relative path is taken in the root; an absolute one must be in it;
- a path with a `..` component is refused;
- the parent directory is resolved with its symbolic links and must still be
  in the root;
- a file to read is opened with `O_NOFOLLOW` and must be a regular file; a
  file to write must not exist yet (a screenshot is created with `O_EXCL`),
  and a directory must be a real one or is made in the root.

The tools that name files: `upload` and a batch's `upload` (read); `download`
`saveAs` (new file) and `setDirectory` (directory); `recording`, `tracing`,
`profiler` (new file); `image_compare` (read, and `diffPath` a new file);
`view.screenshot` `to:{file}` (new file). `ffmpegPath` and `ffprobePath` are
refused: the programs a recording runs are the host's (`--ffmpeg`,
`--ffprobe`). Scripts run by `code` make their calls as the agent that ran
them. A refused path is `path_refused`, naming the path and why; a batch
reports it as its `pathRefused` error before any action is sent. A host (role
`host`, and every protocol 0 connection) names files anywhere, as before. An
agent's `hello` reply adds `"files":"/resolved/root"`. The root is left in
place when the session closes, for the host to collect what its agents saved.
The engine checks an agent's download save as well: `saveAs` and
`setDirectory` carry the root, and the engine writes only below it, through
no symbolic link, makes no directory and replaces no file. MCP clients
(`mcp.files`) and named command-line sessions (`NAME.files`, `--output`
included) are held to a root of their own the same way.

The raw tools are not held to the root: `devtools`, `submit`, `result`,
`cancel`, and `command`, `bidi` and a batch's `command` action (only in `all`).
They reach every DevTools method and engine command, and files hide in them
where no field list can follow (a context's `recordVideo.dir`, a path inside a
base64 screenshot-comparison config, a `file://` navigation). They can also
answer a person's prompts through the engine's own `host` command, which
`prompt.answer` keeps to hosts (`AnswerPerson`'s `path_problem` checks a
host's paths). So, as with the `network` and `state` groups, a `devtools`
grant gives an agent the machine's files; a host grants it only to an agent
it trusts with them. Page data that looks like a path (an IndexedDB
`keyPath`, a cookie's `path`) is not a file and is never checked.
- Napdock's panel helper and its agent process cannot talk to each other
  directly (decision record, lines 118-120). Its executor would have to mint
  the grant through the library, or run with `--grants optional`.

**Ops.**

| Op | Role | Params | Result |
| -- | ---- | ------ | ------ |
| `hello` | any | above | above |
| `session.status` | any | – | `{pid, session, idleTimeoutMs, protocols:[0,1]}` |
| `session.close` | host | – | `{closed:true}`; all owners' tabs close, as `_session_close` does today |
| `session.grant`, `session.revoke` | host | above | `{grant}` / `{revoked:true}` |
| `cookies.import` | host | `profile` (`default` or a saved profile's name), `cookies` (each as `addCookies` takes one) | `{imported, refused, profile}`; never echoes a cookie |
| `tabs.list` | any | – | `{tabs:[Tab], cursor}` |
| `tabs.open` | any | `url?`, `by?` (host only: `human`\|`agent`), `sink?` (host only: `"remote-layer"`) | `Tab` |
| `tabs.close` | host; agent on its tabs | `page` | `{closed:true}` |
| `tabs.navigate` | host | `page`, `url` or `history` | `Tab`; takes the tab |
| `tabs.certificate` | host | `page` | `{page, origin, certificate, connection}`; the last two null when there is none (capability `tab.certificate`) |
| `certificate.accept` | host | `page`, `origin`, `sha256` | `{accepted:true}`; a loopback server's refused certificate only (capability `certificate.accept`) |
| `tabs.sleep` | host | `page`, and its rules: `soundMs`, `answerMs`, `settleMs`, `leaveMs`, `wakeMs`, `ignore` | `Tab`, with `sleeping:true`; `busy` while anything in the tab would be lost (capability `tabs.sleep`) |
| `tabs.mute` | host | `page`, `muted` (bool) | `Tab`, with `muted` (capability `tabs.mute`) |
| `tabs.take` | host | `page` | `Tab` |
| `tabs.share` | host | `share` (bool) | `{share}`; while true, the owner's input and navigation take no tab (capability `tabs.share`) |
| `tabs.release` | host: `human`→`unclaimed`; agent: `agent`→`unclaimed` | `page` | `Tab` |
| `view.attach` | host | `page`, `sink`, `scale?`, `fps?`, `format?`, `menus?`, `replace?` | `{view, engine:{pid}, scale, fps, format, menus?}` |
| `view.attach` (remote layer) | host | `page`, `sink:"remote-layer"`, `screenRect`, `scale?`, `visible?`, `menus?`, `replace?` | `{view, sink, contextId, width, height, scale, engine:{pid}, menus?}` |
| `view.resize` | host | `view`, `width`, `height` (CSS px), `scale?`; a remote-layer view: `screenRect` | `{pixelWidth, pixelHeight}`; remote layer: `{width, height, scale}` |
| `view.place` | host | `view`, `screenRect` (remote layer) | `{width, height, scale}` |
| `view.visible` | host | `view`, `visible` (remote layer) | `{visible}` |
| `view.detach` | host | `view` | `{detached:true}` |
| `view.screenshot` | any | `page`, `format:"png"`, `to:"inline"`\|`{"file":ABS}`; an agent's file is a new one in the files root, relative paths taken there | `{base64,…}` or `{path,width,height}` |
| `input.pointer` | host | `view`, `action:move\|down\|up`, `x`, `y` (CSS px), `button`, `clickCount`, `modifiers` | `{}`; none when sent without `id` |
| `input.wheel` | host | `view`, `x`, `y`, `deltaX`, `deltaY`, `modifiers`, `precise?`, `phase?`, `momentum?` | `{}`; none when sent without `id` |
| `input.batch` | host | `view`, `events:[{op, …}]` (1 to 1000) | `{count}` |
| `view.screen` | host | `view`, `screen` or null, `available?`, `position?` | |
| `view.zoom` | host | `view`, `command?:in\|out\|reset` or `factor?` | `{factor}` |
| `find.start`, `find.next`, `find.previous`, `find.stop` | host | `view`; start: `text`, `matchCase?`, `forward?`; stop: `clear?` | `{}`; results as `view.find` |
| `menu.answer` | host | `view`, `menu`, `item?` | `{}` |
| `input.key` | host | `view`, `action:down\|up`, `key` | `{}`; none when sent without `id` |
| `input.text` | host | `view`, `text` | `{}`; none when sent without `id` |
| `input.ime.set` | host | `view`, `text`, `selection:[start,end]`, `replacement?:[start,end]` | `{}` |
| `input.ime.commit` | host | `view`, `text`, `replacement?` | `{}` |
| `input.ime.cancel` | host | `view` | `{}` |
| `input.edit` | host | `view`, `command:copy\|cut\|paste\|undo\|redo\|selectAll\|delete` | `{}` |
| `agent.call` | any | `page`, `tool`, `arguments`, `expectGeneration?` | the tool's result, plus `controlLost` if the tab was taken meanwhile; `tool:"code"` runs a script over the caller's tools |
| `agent.catalog` | any | – | the tools the role and grant allow |
| `events.next` | any | `cursor`, `timeoutMs` (0 to 25000) | `{events:[Event], cursor}` |
| `prompt.answer` | host; agent per policy | `prompt`, the answer fields | `{answered:true}` |

`Tab` is `{page, url, title, control, profile, generation}`. With host events
(capability `tab.loading`) it adds `loading, canGoBack, canGoForward`. It has
no `favicon`: the engine reports none.

**Crashed tabs and failed loads** (2026-12-08). With host events, `hello`
lists `crash`, and `loadError` when the engine reports failed loads. A `Tab`
may add:

- `"crashed": true` while the tab's renderer is dead: the engine's
  `pagecrash` (or its refusal of a command, if that comes first), until its
  `pagerecovered`. Left out otherwise. A crash ends the tab's load: a
  `tab.loading` with `loading:false` follows if it was loading. The tab
  stays open, its view stays attached and shows nothing live, and the
  session, the engine and the owner's other tabs carry on.
- `"loadError": {"code": -105, "name": "ERR_NAME_NOT_RESOLVED", "url":
  "https://…"}` while the last main-frame load failed: Chromium's net error
  code, its `ERR_…` name (the number as text for a code CEF's list doesn't
  name) and the URL that failed. Never for `ERR_ABORTED`. The tab's `url`
  becomes the failed URL, where Chromium's error page stands. It is cleared
  by the next main-frame commit and by a recovery. Left out otherwise.

Both reach a host through `tab.changed` and `tabs.list`; protocol 0 replies
leave them out. A client that doesn't know them ignores them.

**Certificates** (2026-12-27). With host events, `hello` lists
`tab.certificate` and `certificate.accept` when the engine has them.

`tabs.certificate` and the `tab.certificate` event say which certificate the
tab's document was loaded with, from CEF's SSL status of the committed
navigation, never from a connection of the session's own:

```json
{"page":4,"origin":"https://example.com",
 "certificate":{"subject":{"name":"example.com","commonName":"example.com","organization":""},
  "issuer":{"name":"R11","commonName":"R11","organization":"Let's Encrypt"},
  "validFrom":1700000000000,"expires":1707776000000,"sha256":"9f86…","trusted":true},
 "connection":{"protocol":"TLS 1.3"}}
```

- Dates are milliseconds since 1970, `sha256` is lowercase hex of the
  certificate as sent (DER), and `trusted` is false when Chromium found
  anything wrong with it and it was accepted. Names are the certificate's own
  text: show them as text. A certificate may name nobody in its subject, only
  its hosts; the page's origin is then what it was checked for.
- `certificate` and `connection` are null for an http page, `about:`, `data:`
  and `file:` pages, and a tab whose load failed. `origin` is `""` where there
  is none.
- The event comes when any of it changes, and once a document has committed. A
  crashed tab keeps the last.
- CEF gives the protocol but not the cipher, so there is none here.

A certificate Chromium refuses is a failed load, as before. Its `loadError`, and
no other failure's, adds `origin`, `certificate` (as above) and `acceptable`:
whether a host may accept it, which is only when the origin's host is
`localhost`, a name under
`.localhost`, in `127.0.0.0/8` or `::1`. The engine never accepts one itself.
A host that has asked the person sends `certificate.accept {page, origin,
sha256}` with what the `loadError` said, then navigates again. An acceptance:

- must name the certificate that this page was last refused for, or it is
  `not_acceptable`, as it is for any host that is not this machine. No setting
  changes that.
- holds for that origin (scheme, host and port), that certificate and that
  profile (the engine's context), until the profile's context closes or the
  engine ends. The engine keeps it in memory. A server with a new certificate
  is asked about again.
- is for documents a tab loads. CEF refuses a subresource's bad certificate
  without asking, except that Chromium allows, by itself, a certificate that
  was accepted for the same host name on another port. The engine makes
  Chromium forget it before a tab goes to another port of that host, so a page
  there is asked about on its own. An open page of the accepted origin may
  then fail new connections until it is loaded again.
- leaves a mark in a saved profile while the engine runs: Chromium writes what
  it was told to allow there. The engine has it forgotten when the profile
  opens, before anything loads, and when it closes, so no later run uses it.

**Recovering a crashed tab.** A host's `tabs.navigate` recovers it:

- The session sends the engine `recoverPage` aimed where the navigation
  goes: `{url}`, `{history:"back"}` or `{history:"forward"}`, or nothing
  for `reload`, which reloads the page that crashed. A page that crashes
  its renderer as it loads is never loaded again on the way out. With no
  history entry that way, the recovery reloads.
- An engine that can't aim a recovery (its `ready` lacks `recoverTarget`)
  reloads the page, and the navigation then runs on it.
- One recovery runs per tab at a time. A navigation that arrives while
  another is recovering the tab waits for it, then runs its own command on
  the live tab. (The engine refuses a second aimed `recoverPage` while one
  is under way, "Native renderer recovery is already in progress", rather
  than drop its target; a plain one joins the first. It refuses a `url` it
  would not navigate to, as `navigateFrame` does.)
- An agent's `navigate` and `history` (`back`, `forward`, `reload`) calls
  recover the tab the same way, with their own `waitUntil`; the call's
  result is the recovery's.
- A recovery that fails is `navigation_failed` with a plain message: the
  page crashed again, or could not be recovered (the engine's reason). The
  tab stays crashed. When the recovery's own load failed, the tab has both
  `crashed` and `loadError`; the next navigation recovers it again.
- Any other call on a crashed tab, a host's or an agent's, is refused as
  `page_crashed`. `tabs.stop` answers, as there is nothing to stop.

**Sleeping tabs** (2026-12-27). A hidden tab stops drawing but keeps its
renderer's memory. `tabs.sleep {page}` ends that renderer and keeps the tab:
its page number, control, generation, URL, title, history, session storage and
certificate. With host events, `hello` lists `tabs.sleep` when the engine can.
A `Tab` then always has four more fields (protocol 0 replies leave them out):

| Field | True while |
|---|---|
| `audible` | a video or audio element in the page plays with sound, or the page speaks; a sound only a script holds (Web Audio, a player outside the page) keeps the tab awake, but is not listed |
| `capturing` | the page has a camera or a microphone; another live media track or a recorder keeps the tab awake, but is not listed |
| `edited` | something was typed, pasted, cut, deleted, dropped or picked from a menu, or a file chosen, since the document loaded; or a form control differs from what the page set in its markup. In any frame |
| `sleeping` | the tab's renderer was ended by `tabs.sleep` |

`edited` stays true until the main frame has a new document. The engine can't
tell a message that was sent from one that was not.

`tabs.mute {page, muted}` silences a tab, or lets it sound again. It lasts
through navigations, a sleep and a crash, takes no tab and wakes none. A muted
tab that plays is still `audible`, so a host can show both. With the capability
`tabs.mute` a `Tab` always has `muted` (protocol 0 replies leave it out).

*When they are read.* Input, a chosen file, a camera or microphone and the
start of a sound, whatever makes it, are known at once. A sound's end and forms
are read from the page, by `tabs.list` and `tabs.sleep`, so a `tab.changed` for
them can come late, and a host must not decide from the fields alone:
`tabs.sleep` looks at everything again and is what decides. Of a page that
sounded, a listing also looks for a player that only a script holds, at most
every 15 seconds, so the end of such a sound can come that much later. Sound a
page mixes itself (Web Audio) is listed until the first listing after it began.

`tabs.sleep` refuses with `busy` (retryable) and says why. First of all it must
lose nothing a person typed or was doing, so whatever it can't tell is `busy`
too: a frame that does not answer, a script that fails. The session refuses
when:

- a view is attached (an input-only view is the client library's own and the
  session does not know of it: a host does not put a tab it shows to sleep);
- a call or input is running on the tab, or a prompt is open in it;
- it is loading, crashed, or its last load failed.

The engine refuses when:

- `audible`, `capturing` or `edited` is true, a script plays, captures or
  records what those do not list, or a picture-in-picture window is open;
- it played a sound within `soundMs`, or a video or sound in it was paused part
  way (`paused`);
- a call to another person is open (`RTCPeerConnection`), or a wake lock is
  held;
- the page, a frame or a worker of it is sending something, or waits for the
  answer to it: a request that is not `GET`, `HEAD` or `OPTIONS`, nor a beacon,
  which Chromium sends whether the page is there or not. An answer that
  began counts until it ends, or until nothing more of it came for `answerMs`;
- it is connected to a Bluetooth, HID, serial or USB device;
- it shows a PDF (`pdf`), may show notifications (`notifications`), or changed
  its title or icon while nobody saw it, `settleMs` or more after it loaded
  (`changes`): a message may have come. Being shown to a view or an agent ends
  that last one;
- a dialog or prompt, another command, a download, a recording, a stream, a
  frame subscription, a protocol trace or a DevTools window is open;
- the document came from a form's `POST`, or is not `http`, `https` or `file`:
  loading it again would send the form again, or give another document;
- the page and another open one can reach each other (`window.opener`), a shared
  worker serves its origin, or a service worker does and another tab of that
  origin is loading or began a request within `answerMs`;
- the page objects to being left. A `beforeunload` event asks each frame, last
  of all and only when nothing else keeps the tab awake. A handler that does not
  object does not count: most pages have one;
- the renderer also holds another tab. The renderer checks this itself.

*Rules a host may choose*, for each `tabs.sleep`, since apps differ in what a
hidden tab is for. A rule left out is Chrome's, where Chrome has one. A rule of
the wrong type, or an unknown name in `ignore`, is `invalid_request`:

| Rule | Default | |
|---|---|---|
| `soundMs` | 60000 | how long after a sound the tab stays awake; 0: only while it plays |
| `answerMs` | 60000 | how long the tab waits for more of an answer that began. A page that ignores the answer is never seen to finish |
| `settleMs` | 5000 | how long after its load a page may still set its title and icon |
| `leaveMs` | 1000 | how long the page may take over its `pagehide` handlers, 290 seconds at most; 0 does not run them |
| `wakeMs` | 15000 | how long an `agent.call` or `view.screenshot` that wakes the tab waits for it to load, 300 seconds at most |
| `ignore` | `[]` | reasons that do not keep the tab awake: `changes`, `notifications`, `pdf`, `paused` |

The rest is not a choice: what a person typed, sends, plays, or has a camera, a
call or a device open for. The host decides the rest of what a browser does:
which tabs it never puts to sleep (one it shows, a pinned one), and how long a
tab goes unseen first.

*Not seen*, so not refused: work in a dedicated worker, a canvas or script
state the page has not saved, a web lock, an open `WebSocket`. Chrome's own
discarding of tabs has the same limits.

*How it ends.* The engine asks the page's renderer whether it may exit, rather
than killing a process that may hold something else. The page then gets the
events one that is left gets: `visibilitychange`, unless it was hidden before,
and `pagehide` with `persisted:false`, in every frame. `sendBeacon`, a
`keepalive` fetch and `localStorage` work from there. These events are the
engine's own (`isTrusted` is false) except in a frame of another site, and
`unload` handlers do not run. Then the renderer exits. If it could not after
all, since the page was too busy, the page gets `pageshow` with
`persisted:true`. The engine sends a `sleeping` host event, not `pagecrash`: a
sleep is not a crash. It does not make a hidden page visible to look at it.

*Waking.* Any operation that needs the page wakes it first: `view.attach`,
`view.screenshot`, `tabs.navigate`, `agent.call`, and input. `tabs.list`,
`tabs.take`, `tabs.release`, `tabs.certificate`, `tabs.close`, `tabs.stop` and
events do not. The session wakes a tab as it recovers a crashed one: a
navigation goes straight to its target without loading the old page first; for
anything else the page is loaded again. `tab.changed` then has
`sleeping:false`. An `agent.call` and `view.screenshot` that woke the tab wait
up to `wakeMs` for it to load before they read it; a page that never finishes
is read as it is then.

- `tabs.stop` ends a wake, or the recovery of a crashed tab, as it ends any
  load: what waited for it is refused as `navigation_failed`, and the tab stays
  asleep, without a `loadError`, until the next operation.
- A navigation elsewhere takes the wake's place at once. What waited for the
  wake gets the tab with the new page.
- A wake whose load fails refuses the operation as `navigation_failed`. The
  tab has both `sleeping` and `loadError`; the next operation tries again.
- Back and forward work, as the history is the browser's, not the renderer's.
- The page's `history.state` is put back before its scripts run, if it is still
  the same URL and JSON can carry the state whole, and `document.wasDiscarded`
  is true for that one document, as in Chrome.
- The page's own scroll position is put back once it has loaded, if it is still
  the page that slept (the same URL, not yet left), has grown tall enough within
  two seconds, nothing else scrolled it, and it does not restore its own
  (`history.scrollRestoration`). This is an attempt, not a promise.
  The position of areas that scroll inside the page is not kept, nor is script
  state, nor the refs an agent had.
- A page loaded again is what the server sends now, which may differ. Chrome
  uses what it has cached: without a network its tab comes back, and this one's
  wake fails. An iframe that had gone elsewhere is back at its first page.

**Profiles** (2026-11-29). Where an owner's tabs keep cookies and site data:

- `default`: the engine's own profile, the `--profile` folder.
- A saved profile by name: 1 to 64 of `[A-Za-z0-9_-]`, never `default` or
  `incognito` in any case. The engine keeps it in
  `<profile>/SuiteCut-<name>` (0700), across launches, as a CEF request
  context with that cache path: Chrome makes disk profiles only directly in
  its user data folder. One context at a time has a saved profile open, so
  the session keeps one per profile and every owner's tabs and every import
  use it. The engine refuses a name outside the rule, a second context on
  an open profile, a name that differs only in case from a folder already
  there (on a volume that ignores case), a folder that is a link, and saved
  profiles on an engine launched without a persistent profile
  (`profile_unavailable` from the session).
- `incognito`: one off-the-record context per owner, closed with that
  owner's last incognito tab (popups count), so the next one starts empty.

`hello` takes `profile` (one of the three) or `incognito: true`. Naming one
binds the owner; naming none keeps the owner's (the default to begin with).
Changing it while the owner has a tab open is `profile_in_use`: a tab's
profile is fixed when it opens, and a popup has its opener's. A granted
agent can't name one (`forbidden`); it uses its host's. Bad names and
contradictions (`profile:"Work", incognito:true`) are `invalid_profile`.
The reply carries the owner's `profile`.

`cookies.import` is a person bringing logins over from another browser,
so it is host only. The session sends them to the engine 500 at a time; the
engine takes or refuses a batch whole, so a refused batch is retried one
cookie at a time and only the bad cookies are counted as `refused`. An
engine that dies mid-import is `engine_exited`, and some cookies may have
been added. Imports run one at a time.

**Views.**

- The engine keeps one output per page (`page/source.h`, `surface_output_`).
  So a second `view.attach` on the same page gets `view_busy` unless it
  passes `replace:true`.
- `scale` is per view and defaults to the session's `--scale` (built; see
  "Per-view scale, rate and format").
- Input coordinates are CSS pixels of the view. They are not 0 to 1
  fractions.

**Which input takes a tab.** As today, plus IME and edits:

- It takes the tab: a pointer press, a key down, text, IME set or commit,
  any edit except `copy`, a navigation, a `take`.
- It does not: a pointer move, a wheel, `copy`.

**Events.**

```json
{"events":[
  {"type":"tab.changed","tab":{"page":4,"url":"https://example.com/","title":"Example","control":"human","generation":3}},
  {"type":"prompt.opened","prompt":{"id":"p17","page":4,"kind":"dialog","dialog":"confirm","message":"Leave?","deadlineMs":30000}}
 ],"cursor":42}
```

| Type | Fields | Needs engine work |
| ---- | ------ | ----------------- |
| `tab.changed` | `tab` | no |
| `tab.closed` | `page` | no |
| `tab.loading` | `page`, `loading`, `canGoBack`, `canGoForward` | yes: `OnLoadingStateChange` |
| `tab.title` | `page`, `title` | yes: `OnTitleChange` |
| `tab.certificate` | `page`, `origin`, `certificate`, `connection` | yes: `CefSSLStatus` (built) |
| `tab.favicon` | `page`, `url` | not emitted: the engine has no favicon handler |
| `view.cursor` | `view`, `cursor` (CSS cursor name or `custom` with a PNG) | yes: `OnCursorChange` |
| `view.ime` | `view`, `range`, `caretBounds` (to place the candidate window) | yes |
| `view.find` | `view`, `text`, `matches`, `active`, `final`, `rect` | yes: `OnFindResult` |
| `view.menu` | `view`, `menu`, `state:opened\|closed`, `kind:context\|select`, `items`, `x`, `y`, … | yes: `RunContextMenu`, the select popup |
| `input.failed` | `view`, `op`, `code?`, `message` | no |
| `prompt.opened`, `prompt.closed` | `prompt` / `prompt`, `outcome` | yes, except dialogs |
| `download.updated` | `page`, `id`, `url`, `state`, `receivedBytes`, `totalBytes`, `path?` | not emitted: a download comes as a `download` prompt (`prompt.opened`, `prompt.closed`), with no progress events |
| `resync` | – | no |
| `engine.exited` | – | no |

- The cursor counts events of the connection's owner only.
- Events are kept while at least one `events.next` reader of that owner is
  connected. When none is, only state is kept, and the next reader gets
  `resync` first and should call `tabs.list`. That bounds memory without a
  limit of SuiteCut's own.

**Prompts.**

- `kind` is one of:
  - `dialog` (`alert`, `confirm`, `prompt`, `beforeunload`)
  - `permission` (`permissions: [...]`, `origin`)
  - `file` (`mode: open|openMultiple|openFolder|save`, `accept`)
  - `download` (`suggestedName`, `url`, `mimeType`)
  - `auth` (`url`, `host`, `port`, `realm`, `scheme`, `proxy`)
  - `certificate` (`host`, `port`, `certificates: [...]`)
- The matching answers:
  - `{accept, text?}`
  - `{accept}` for a permission, all of it or none
  - `{paths:[ABS]}` or `{cancel:true}`
  - `{path:ABS}` or `{cancel:true}`
  - `{username, password}` or `{cancel:true}`
  - `{index}` or `{cancel:true}`
  - any of them `{policy:true}`, for today's answer
- The first answer wins; later ones get `prompt_gone`. A dialog left
  unanswered takes the engine's default after 30 s, and `prompt.closed` says `timeout`. A person's
  prompt has no deadline (built as "Prompts that go to the person" says).
- When an agent holds the tab, the agent may answer `dialog` (through its
  tools, as today). The person, through the host, answers `permission`
  (camera, microphone, location, notifications), `file` choosers that read
  the person's files, `auth` (HTTP authentication and client certificates)
  and `download` to disk.
- The engine work: permissions are answered by policy today; file dialogs with nothing pending fall through to
  CEF; downloads and auth are policy; dialogs
  already wait for an answer once subscribed.
- A session in which no host supports `prompts` keeps today's policies.

**Errors.** Every error has `code`, `message` and `retryable` (true only for
`busy`):

| Code | Meaning |
| ---- | ------- |
| `protocol_unsupported` | no common protocol, or protocol 0 is off |
| `hello_required` | a protocol 1 connection began with another op |
| `invalid_request`, `invalid_owner`, `invalid_input`, `invalid_url` | as protocol 0 |
| `not_granted` | the grant is missing, expired or for another owner |
| `forbidden` | the role may not use this op or tool |
| `unknown_tool`, `unknown_page`, `unknown_view`, `unknown_prompt` | missing, or another owner's |
| `view_busy` | the page already has a view |
| `human_in_control` | a person holds the tab |
| `stale_generation` | `expectGeneration` does not match |
| `prompt_gone` | already answered or expired |
| `path_refused` | an agent named a file outside the session's files root, through `..` or a symbolic link, or a new file that already exists |
| `reply_too_large` | over the client's `maxMessageBytes`; for screenshots use `to:{file}` |
| `page_crashed` | the tab's renderer crashed; navigating it recovers it |
| `not_acceptable` | the certificate is not the one the page was refused for, or not a loopback server's |
| `navigation_failed`, `engine_exited`, `unsupported`, `busy`, `failed` | as protocol 0 |

**Ownership and control rules (normative).**

1. A tab belongs to one owner for its whole life. A popup gets its opener's
   owner and control.
2. `control` is `unclaimed`, `agent` or `human`. `generation` increases on
   every control change and at no other time.
3. Input that takes a tab, a host navigation, and `tabs.take` make it
   `human`. While the owner's host shares (`tabs.share` true), input and
   navigation leave the tab as it is, so the person and the agent drive it
   together; `tabs.take` still makes it `human`. Sharing is the owner's,
   kept by the session until changed, and starts off.
4. An agent call on a `human` tab fails with `human_in_control` and changes
   nothing.
5. An agent call on an `unclaimed` tab makes it `agent` before the call
   runs.
6. An agent call whose `expectGeneration` differs from the tab's fails with
   `stale_generation`.
7. A person taking a tab during an agent call does not cancel it (the engine
   cannot preempt). Its result carries `controlLost:true`, and later calls
   are refused.
8. An owner never sees another owner's tabs, views or prompts. They read as
   `unknown_*`.
9. Agent calls of one owner run one at a time; those of different owners
   do not wait for each other. The service keeps one `AgentDriver` per
   owner over the shared `Browser`.

**Limits and timeouts.**

- No size limits beyond the 4-byte length.
- A message must arrive within 2 s of its first byte, and a reply drains for
  up to 10 s, as today.
- `events.next` waits up to 25 s, as `watch` does today.
- A client's own `maxMessageBytes` is respected (`reply_too_large`), so a
  client with a reply limit gets a typed error instead of a dropped connection.

`suitecut-session --version --json` prints the service version and the protocol range it speaks.

### C ABI

`suitecut/embed.h`, in the same `SuiteCut::Client` library, follows `client.h`:
`struct_size` plus `abi_version` in every options struct, opaque handles,
`sc_status` with `sc_error`, idempotent close, destroy only with no call in flight,
and no callbacks. Read [embed.h](../../native/client/include/suitecut/embed.h) for
the functions; "The embed header" above lists what it does and does not carry.

**ABI v1 callers stay unbroken.**

- `client.h` and `SC_ABI_VERSION` (1) do not change. The library checks
  `abi_version == SC_ABI_VERSION` and `struct_size == sizeof` exactly
  ([c_api/client.cpp](../../native/client/src/c_api/client.cpp)), so raising
  `SC_ABI_VERSION` would reject every compiled v1 caller.
- The embedding structs carry `SC_EMBED_ABI_VERSION` instead.
- New status values are macros of type `sc_status`, returned only by `embed.h`
  functions, so code written against v1 never sees them.

**Threading.**

- Every function may be called from any thread. Each blocks for at most its
  timeout.
- A session keeps one request connection under a lock, one connection for
  events, and one per view for input. Pointer moves coalesce on the view's
  connection.
- A library sink owns one receiving thread per view. It queues frames and
  never calls the host.
- There are no `suitecut::Session` or `suitecut::View` C++ classes; `embed.h`
  is the only API over this implementation.

**The plain-control path.** `sc_client_*` is unchanged. A program that wants
plain control of a session's tab uses `sc_agent_call` with the driver's
tools. One that wants raw engine commands keeps `sc_client_launch`. Exposing
raw engine commands through a session is deliberately left out, because it
would bypass ownership.

### Surface sinks per platform

**macOS (built; `SC_SINK_MACH_BOOTSTRAP` is today's path).** The host checks
in a name; the frame message is as in Part 1. Additions:

- The engine reports its `pidVersion` (`audit_token_to_pidversion` on its
  own task's audit token), and receivers compare it with the trailer as well
  as the process id.
- The library's sink validates the audit trailer and the message fields, without a side limit, and requires the
  surface's pixel format to be `420f`.
- The reuse rule is part of the contract: a receiver raises the surface's
  use count before reading it.

`SC_SINK_LIBRARY` on macOS is the same message received by the library.

**Linux (proposal, untested).**

- The host listens on an AF_UNIX path in a private directory.
- The engine connects, and for each frame sends a small header
  (`'GBS1'`, width, height, fourcc, plane count, strides, offsets, modifier,
  timestamp) with the dmabuf fds as `SCM_RIGHTS`.
- The host checks `SO_PEERCRED` against the engine's pid.
- The engine must copy CEF's planes into buffers it allocates (GBM or
  Vulkan), because CEF's fds are valid only during the callback.
- CEF 156 allocates Linux off-screen frames from GBM when shared textures
  are on. Without a render node it delivers nothing, so the engine turns
  them on only after checking for one, and uses CPU frames otherwise. No
  sink in this contract carries CPU frames yet; a shared-memory sink for
  Linux machines without a GPU is not built.
- Still unknown, for a machine with a GPU: which formats and modifiers;
  whether the descriptors import in another process; and how to fence
  (implicit sync or sync files).

**Windows (proposal, untested; needs an engine port first).**

- The host creates a named pipe and passes its adapter LUID.
- The engine copies CEF's texture into a texture it owns on that adapter,
  creates an NT handle, and duplicates it into the host process
  (`DuplicateHandle` with the host's pid from the pipe,
  `GetNamedPipeClientProcessId` for the check in both directions).
- It sends the handle value with the frame header. Without a keyed mutex
  (CEF's own texture has none), reuse follows a rule like macOS's: the host
  acknowledges a frame before the engine draws into it again.

### MCP joining a session (proposal, not built)

```bash
suitecut-native-control --mcp --join example --session-dir /abs/run --owner chat-42 --grant-env SUITECUT_GRANT --tools core,debug
```

- **Joining.** `--join NAME` joins an existing session and never launches a
  browser. With `--start --runtime PATH` it may start the session the way
  the library does.
- **Identity.** It sends `hello` with role `agent` and the grant read from
  the named environment variable, which it then removes from its
  environment, as it already does for the credential vault.
- **Tools.** The tool list is what the grant allows, narrowed by `--simple`
  or `--tools`. A flag can narrow the grant but never widen it.
- **Tabs.** A `tabs` tool (`list`, `open`, `close`,
  `release`); an optional `page` argument when the owner has one tab;
  `navigate` without `page` opens the first tab; `human_in_control` and
  `stale_generation` returned as tool errors with their code; and
  instructions that give the call order and the untrusted-content rule.
- **Host limits.**
  - The grant's tool groups.
  - The service's `--allow-schemes` for every navigation, agent ones
    included.
  - `--simple` for observe, act and wait only.
  - The prompt policy (which prompt kinds an agent may answer).
- **What it does not do.** `--join` cannot be combined with named commands
  or `--connect`.

### The session service as a product target

- Built: `native/client/session/`, in the client CMake project
  (`SUITECUT_CLIENT_BUILD_SESSION`, on by default). It
  builds `suitecut-session` against `SuiteCut::Client`.
- Modules:
  - `control_session.cpp`: socket, startup lock, accept loop, peer checks.
  - `host.cpp`: tabs, control, per-owner agents, events and grants.
  - `protocol.cpp`: protocol 0 and 1 parsing and replies.
  - `main.cpp`: the CLI.
- `suitecut-native-control` keeps its single-client named sessions. The
  shared socket code is a private static library used by both programs.
- The `suitecut-shared-session` name ships as a second program built from
  the same objects, for as long as protocol 0 is served.

### A second sample host

`native/client/examples/embed-macos/` is part of the
client project's examples on macOS and is not installed. It builds
`suitecut-embed-sample`, an AppKit app in about 1,050 lines of Objective-C++,
using only `embed.h`:

- One window: a bar with back, forward, reload, an address field, a
  Take over / Hand back button and a status line, over a view whose
  `CALayer` shows the frames.
- It starts from `--runtime PATH`, with an optional
  `--signing-requirement`. It starts or joins session `suitecut-sample` as
  owner `sample`, opens one tab and attaches an `SC_SINK_LIBRARY` view the
  size of its view.
- A thread waits in `sc_view_next_frame` and hands each frame to the main
  thread. The main thread sets the layer's contents to the surface and
  releases the frame that was on screen before it.
- Mouse, scroll and keys go to `sc_view_pointer`, `sc_view_wheel` and
  `sc_view_key`. Keys that are not text map to DOM key names, and modifier
  changes become key presses and releases. Text goes to `sc_view_text`.
  Resizing the window resizes the view.
- An event thread posts `tab.changed` to the main queue, which updates the
  address, the button and the status line.
- Quitting shuts its session down unless `--keep-session` is given.
- `--click X,Y`, `--type TEXT`, `--snapshot PNG` and `--exit-after SECONDS`
  make an unattended run. The snapshot is the frame on screen at quit.

What it proves:

- Nothing in the API is named after a particular host app.
- A host can receive frames directly, with no relay process.
- Owners are the host's own strings.

It also shows the window title from `tab.title`; the reload button stopping a
load, and back and forward following `canGoBack` and `canGoForward`; the page's
cursor as an `NSCursor`; dialogs as `NSAlert` sheets answered with
`sc_prompt_answer_dialog` (session flag `SC_SESSION_PROMPTS`); open and save
panels and sheets for a person's prompts; `NSTextInputClient` for IME; and an
Edit menu whose commands go to `sc_view_edit`.

### Tests

| Test | What it covers |
| ---- | -------------- |
| `native/client/tests/unit/shared_session_test.cpp` | Protocol 0 against `tests/support/session_fake_engine.cpp`: framing, `_session_status` and `_session_close`, owner isolation, `human_in_control`, take and release generations, popup inheritance, `engine_exited` |
| `native/client/tests/unit/session_protocol_test.cpp` | Protocol 1: the handshake, detecting a protocol 0 service, roles and grants, `expectGeneration`, claiming before the call, the event cursor, views and input, host events and held dialogs |
| `native/client/tests/unit/session_profiles_test.cpp` | Profiles and `cookies.import` |
| `native/client/tests/unit/embed_test.cpp`, `embed_header_test.c` | `embed.h` against the fake engine, and the header as a C translation unit |
| `suitecut-native-cef_host_events` (`ctest -L embed-host-events`) | Host events, prompts, IME and edit commands against the real engine |
| `suitecut-native-cef_embed_frames` (`ctest -L embed-frames`, macOS) | Frames through `embed.h` against a real runtime |
| `scripts/verify-embed-sample-macos.py`, `scripts/verify-embed-kit-macos.py` | The sample host and the kit, on macOS |

### Open items

- **Who may close a session.** A protocol 0 connection, which is any same-user
  process, can still send `_session_close`. Refusing it is not a security boundary:
  a same-user process can also signal the worker. The choices are to keep it, to
  have the CLI's `close` speak protocol 1 as a host and stop answering
  `_session_close` when `--protocol-0 off`, or to stop answering it altogether. It
  stays as it is while hosts rely on it.
- The Linux and Windows frame paths (see "Surface sinks per platform").
- Whether `embed.h` should also take a socket path directly. Today a long
  session directory is refused with the limit named.
- A platform field for `tests/cef` cases, so macOS-only workflows such as
  `cef_embed_frames` can join `manifests/cpp.json`.
- Whether `view.focus` is needed separately from input for caret and IME.
  It is not built: the service refuses the op as unknown.
- **A navigation's commit without host events.** Protocol 0's `tabs.navigate`
  still waits for the load's end, and a page that never finishes loading fails it
  with `navigation_failed` after 30 s.
- **Client certificates on a real engine**, and remembering permissions per origin
  (see "Prompts that go to the person").
- **Permission prompts on headless Linux**: why CEF refuses geolocation,
  notifications, MIDI sysex and clipboard read before `OnShowPermissionPrompt`
  there. A headless macOS engine asks.
- **Agent tools for an embedded session**: `embed.h` cannot give agents the
  `network` tools, so they cannot set `network.credentials` there.
- **Custom cursors.** `view.cursor` says `custom` with the hotspot and size, but
  not the image.
- **A popup's first dialog** can come before the session subscribes the popup's
  dialogs, and then gets the engine's default answer.
- **Dialog deadline.** The engine's 30 s applies when a person answers too.
