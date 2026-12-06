# Remote layer hosting: spike, 2026-12-06

**Question.** Can another process's window show the engine's own compositor
output through a remote Core Animation layer (`CAContext` published by one
process, `CALayerHost` in another, as Safari and Chrome do) instead of the
engine sending frames?

**Answer: yes, with a windowed browser.** Run the page as a CEF windowed
(Alloy) browser in an engine window that is never on screen. Chromium's GPU
process already publishes that page through a remote `CAContext`. The engine
reads the contextId, or wraps it in a context of its own, and the host shows
it with a `CALayerHost`. No frame crosses a process boundary: the window
server composites the GPU process's layers straight into the host's window.
Compared with today's OSR → NV12 → Mach path, on the same machine, page and
input channel:

| | Today: OSR → NV12 → Mach | Remote layer, windowed |
| -- | -- | -- |
| Input to visible change, median | 20–24 ms (some runs 39 ms) | **10–12 ms** |
| Input to visible change, p90 | 28–48 ms | **13–15 ms** |
| Frame rate | `windowless_frame_rate` (60 or 120), not vsync | **display vsync (144 on a 144 Hz screen)** |
| Engine CPU, animated page | 45% at 120 fps | **22–35% at 144 fps** |
| GPU utilisation, animated page | 22% at 120 fps | **13–21% at 144 fps** |
| Host CPU | 2–4% (receive thread, layer updates) | **0%** |
| Static page | ~1% engine CPU | ~1% engine CPU |

Publishing OSR frames through a remote layer instead of Mach messages
(option 3 below) works, but it is no faster than today: the cost is in
CEF's OSR capture pipeline, not in the transport.

Getting there means real engine work. The engine would create a windowed
browser for each page a person views: keys and wheel go in as native
`NSEvent`s, native popups need the hidden window placed over the host's
view, and recording and streaming need another frame source. See
[What it takes](#what-it-takes).

## Setup

- Apple M4 (Mac16,12), macOS 27.0.1. Main display 1920×1080 at 1x and
  144 Hz; second display 3840×2160 (looks like 1920×1080) at 2x and 60 Hz.
  Another session's `cargo` build was running during some runs; load average
  2–5.
- CEF 156.0.30+g6028375 (Chromium 156.0.8078.96), the official SDK that
  `.suitecut/kit-engine-build` uses. The probe is copied into a clone of that
  build's `suitecut-browser.app` as its main executable, so it runs with the
  engine's framework, helper apps and renderer sandbox.
- Code: `native/spikes/remote-layer/` (throwaway, not in CMake).
  - `probe.mm`: a CEF browser shown three ways, `--mode=`:
    - `osr-mach`: today's path; it compiles `media/surface_output.mm` in
      unchanged.
    - `osr-remote`: OSR paints copied into a BGRA ring and set as a layer's
      contents in the probe's own remote `CAContext`.
    - `windowed`: an Alloy windowed browser in a hidden window. With
      `--publish=gpu` it hands out the GPU process's contextId; with
      `--publish=own` it hands out a context of its own that hosts the GPU's.
  - `host.m`: a window that shows the probe with a `CALayerHost`, or by
    receiving NV12 IOSurfaces on a checked-in Mach port as the embed kit does.
    It measures by capturing its own window with ScreenCaptureKit.
  - `build.sh`: `ENGINE_BUILD=… CEF_ROOT=… OUT=<scratch> ./build.sh`.
- Every mode got the same page, flags and input channel (host → probe stdin).
  Absolute latencies leave out the session socket hop, which is the same for
  every mode. Engine switches matched the engine's defaults:
  `--disable-renderer-backgrounding --disable-background-timer-throttling
  --use-mock-keychain`.

## 1. Where the engine gets a layer tree

1. **CEF windowed mode in a hidden window: works.**
   - Create a borderless `NSWindow` and the browser with
     `CefWindowInfo::SetAsChild(contentView, rect)` and
     `runtime_style = CEF_RUNTIME_STYLE_ALLOY`.
   - Chromium's `ui::DisplayCALayerTree` puts a `CALayerHost` under
     `RenderWidgetHostViewCocoa`. Its `contextId` is the GPU process's remote
     `CAContext`.
   - The probe finds it by walking the view's layers. It takes the newest
     non-hidden host with a non-zero id: after a cross-process navigation the
     old view's host lingers.
   - The host showed the page live on the first try.
2. **Chromium's CALayer output in OSR: not available.**
   - `CefRenderHandler` has no layer or contextId callback; OSR paints come
     from a frame-sink capturer as IOSurfaces.
   - Getting a context out of OSR would mean patching CEF's OSR compositor,
     which has no accelerated widget.
3. **The engine's IOSurfaces as a layer's contents: works, buys nothing.**
   - Each `OnAcceleratedPaint` surface is blitted (Metal) into a ring of four
     BGRA IOSurfaces. Ring entries the window server still uses are skipped.
     The copy is set as `contents` of a layer in the probe's own
     `[CAContext contextWithCGSConnection:CGSMainConnectionID() options:@{kCAContextCIFilterBehavior:@"ignore"}]`.
   - The copy is needed: CEF's surface is only lent for the callback.
   - Latency and engine CPU match today's Mach path. The only gain is 2–4% of
     host CPU and the host's receive thread.

A variant of 1, `--publish=own`, makes the host's id stable:

- The engine makes its own remote context, adds a `CALayerHost` for the
  GPU's context inside it, and gives the host its own id.
- When the GPU context changes (cross-site navigation, GPU crash, hide and
  show), the engine retargets the inner host and the host's id stays the
  same. Tested: one outer id through a navigation and a GPU kill.
- The extra hop cost nothing measurable: latency 10.5–10.9 ms against
  10.1–10.3 ms, engine CPU 22% against 25%.

## 2. Hosting

The host does three things:

```objc
CALayerHost* layer = [NSClassFromString(@"CALayerHost") layer];
layer.contextId = contextId;
[viewLayer addSublayer:layer];
```

`CALayerHost` and `CAContext` are private QuartzCore classes. That's fine
for a Developer ID app like Napdock, not for the Mac App Store.

**Live content, latency, fps.** Medians of 40 inputs. Each was timed from
writing the input to the engine to the ScreenCaptureKit display time of the
first frame whose centre flipped colour. The page has a small spinner so
capture keeps delivering frames. Two interleaved rounds:

| Mode | Clicks, median (p90) | Keys, median (p90) |
| -- | -- | -- |
| windowed, remote layer | 11.6 (14.6), 11.4 (15.3); ordered out: 10.1 (12.9) | 9.9 (15.4), 10.4 (13.2); ordered out: 10.3 (13.6) |
| osr-remote, 60 fps | 40.1 (47.8), 23.0 (30.5) | 21.1 (27.4), 24.0 (29.4) |
| osr-mach (today), 60 fps | 38.6 (44.4), 23.8 (29.1) | 19.9 (28.9), 23.2 (32.0) |
| osr-remote, 120 fps | 20.1 (30.6), 23.2 (29.7) | 23.5 (30.5), 23.4 (30.8) |
| osr-mach (today), 120 fps | 39.0 (44.3), 21.8 (28.3) | 21.6 (30.4), 22.1 (30.0) |

- OSR latency doesn't improve at 120 fps, and round 1's OSR clicks were
  bimodal (about 39 ms).
- The windowed path follows the display's vsync. The page's rAF rate was
  140–145 per second on the 144 Hz screen.
- OSR runs at whatever `windowless_frame_rate` says: 60 or 120 paints/s.
  Its rAF matched that: 58–60, 112–120.
- ScreenCaptureKit could not count presented frames above about 80–100/s.
  It saw 81/s even for the host's own display-link animation. So fps comes
  from the page and the engine, not from capture.

**CPU and GPU.** 10 s sample, `top` per process; GPU is IOAccelerator
"Device Utilization %". Medians of 3 rounds. The animated page is a CSS
transform animation plus a rAF counter.

| Mode, animated page | Host | Engine (6 procs) | WindowServer | GPU |
| -- | -- | -- | -- | -- |
| windowed, 144 fps, window off-screen | 0.0 | 35.2 | 44.9 | 13 |
| windowed, 144 fps, window ordered out (1 run each) | 0.0 | 22.0–24.8 | 45–52 | 19–21 |
| osr-remote, 120 fps | 0.0 | 47.2 | 46.0 | 23 |
| osr-mach (today), 120 fps | 4.2 | 45.3 | 46.4 | 22 |
| osr-remote, 60 fps | 0.0 | 28.4 | 27.6 | 12 |
| osr-mach (today), 60 fps | 2.4 | 28.3 | 28.1 | 12 |
| windowed, static page | 0.0 | 1.0 | 1.4 | 1 |
| osr-mach, static page | 0.0 | 0.6 | 1.9 | 1 |

Per frame, the windowed path costs the engine about half of what OSR does
(0.15–0.24% against 0.38% of a core), at a higher frame rate.

**Resize.**

- The host resizes its `CALayerHost` and tells the engine. The content
  follows within a few frames, at the right size.
- It isn't atomic. One captured frame showed the host window still at the
  old size while the engine's content had already shrunk, with the host's
  background in the gap.
- Chrome avoids this by fencing the two processes' CA transactions together
  (`CAContext` fence ports). Today's OSR path has the same race, so this is
  not a regression, but fences would be the way to make live resizing clean.

**Host window occluded or minimised.**

- The remote layer keeps working, and the engine keeps rendering at full
  rate: 144 rAF/s with the host covered by another window and while it was
  minimised. The engine can't see the host's state.
- So the host must report its visibility, as for any embedding.

**Display scale.**

- A windowed page renders at the backing scale of the screen its hidden
  window's frame lies on, even while the window is ordered out.
- Moving the ordered-out window's frame over the 1x screen gave
  `devicePixelRatio` 1, over the 2x screen 2. It changed live and the
  contextId stayed the same.
- A window with no screen (far off-screen) got 2, the largest scale.
- 1x content in a host on a 2x screen is visibly blurry; 2x content on a 1x
  screen is sharp but renders four times the pixels.
- So per-view scale is natural here: each view has its own window, which the
  engine places over a screen with the host's scale. (See also the next
  point.)

**Native popups.**

- In windowed mode a `<select>` opens a real `NSMenu` drawn by the engine
  process, at the engine window's screen position.
- With the window parked off to one side, the menu showed up there, away
  from the host's view.
- With the engine's ordered-out window frame set to the host view's screen
  rectangle, the menu opened exactly over the `<select>` in the host. It's a
  native macOS menu, as in Safari.
- The engine kept serving commands and the page kept running while it was
  open.
- Not tested: choosing an item with real mouse and keyboard while the host is
  the active app, context menus, tooltips, date pickers, drag and drop.

**GPU process crash.** Killing the GPU helper (`--type=gpu-process`, the
probe's own child):

- A new GPU process and a new contextId within a second; the host followed
  and the page was live again at 144 rAF/s.
- With `--publish=own` the host's id never changed.

## 3. Throttling of the hidden engine window

The page's rAF rate on the 144 Hz screen, 4 s after load:

| Engine window | No switches | Engine's two switches | + `--disable-backgrounding-occluded-windows` | That switch alone |
| -- | -- | -- | -- | -- |
| ordered out | 144–145 | 144 | 144–146 | 144–145 |
| far off-screen, ordered back | 144–145 | 144–145 | 144 | 144 |
| alpha 0 | 144–145 | 143–144 | 142–144 | 144 |
| on screen, behind the host | 140–144 | 143–144 | 144 | 142–144 |
| miniaturised | 143–144 | 143–144 | 140–144 | 140–144 |

- A steady-state Alloy windowed browser in this accessory-policy process
  wasn't throttled in any state, even with no switches.
- There's one trap. The window was ordered back off-screen and moved between
  screen positions (`setFrameOrigin:` + `orderBack:`). After a cross-site
  navigation, the new `RenderWidgetHostViewCocoa` was then created hidden.
  It drew nothing (no `CALayerHost` at all) until the window was ordered out.
- `--disable-backgrounding-occluded-windows` didn't prevent that.
- Keeping the window **ordered out** and setting its frame while it stays
  out avoided it: cross-site navigations then came up at once, at 144 rAF/s.
- To stop rendering on purpose, the engine hides the browser's view
  (`setHidden:YES`). rAF stopped entirely. Showing it again gave a new GPU
  contextId, which `--publish=own` hides from the host.
- `CefBrowserHost::WasHidden` is OSR-only.

Recommendation:

- Ordered-out window, frame kept on the host view's rectangle.
- Keep the engine's two existing switches.
- Visibility driven by the host through `setHidden:` on the view.

## 4. Input

The remote layer doesn't touch input: the host forwards input over the
session as today. What changes is how the engine injects it into a windowed
browser:

| Input | `CefBrowserHost` call | What worked |
| -- | -- | -- |
| Click, pointer move, hover | `SendMouseClickEvent`, `SendMouseMoveEvent` work | the same |
| Keys | `SendKeyEvent` reaches nothing: the page never has focus in a window that is not key | An `NSWindow` subclass returning `YES` from `isKeyWindow`, `makeFirstResponder:` on `RenderWidgetHostViewCocoa`, `SetFocus(true)`; then `keyDown:`/`keyUp:` with `NSEvent`s on that view. `document.hasFocus()` turned true and every key arrived. |
| Wheel | `SendMouseWheelEvent` does nothing (scrollY stayed 0) | `scrollWheel:` on the view with an `NSEvent` from `CGEventCreateScrollWheelEvent2` scrolled exactly (5 × 120 px → 600). Native events can also carry trackpad phases and momentum, which the OSR path can't express. |
| IME | `ImeSetComposition` is OSR-only | Not tested. It would go through the view's `NSTextInputClient` methods (`setMarkedText:…`, `insertText:…`). |
| Edit commands | `CefFrame::Copy()` etc. work in any mode | Not tested. |

## 5. Protocol, host duties, security

**Protocol** (an extension of protocol 1's `view.*`):

- Capability `view.remoteLayer`, advertised only by an engine that can do
  it (macOS).
- `view.attach {page, sink:"remote-layer", screenRect, scale?}` returns
  `{view, contextId, pixelWidth, pixelHeight, scale}`.
  - `screenRect` is the host view's rectangle in global screen points. The
    engine puts its ordered-out window there, so the scale is right and
    native popups land over the view.
  - With an engine-owned context, `contextId` stays fixed for the view's
    life.
- `view.resize` gains the screen origin, or a `view.place {view, screenRect}`
  is added. Hosts send it on window move, resize and screen change.
- `view.visible {view, visible}`: the host is covered, minimised, or showing
  another tab. The engine hides the browser view and rendering stops.
- Event `view.layer {view, contextId}` in case the id ever changes (for an
  engine that hands out the GPU's id directly).
- `view.detach`: the engine sets its inner host's id to 0, so the old outer
  id shows nothing from then on.
- `input.wheel` gains `phase`, `momentumPhase`, `precise`; `input.key` keeps
  its fields. The engine turns them into native `NSEvent`s for windowed
  views.
- Later: a fence handle on `view.resize` for atomic resizes.
- A page can't switch between OSR and windowed: CEF fixes that when the
  browser is created. So the session would create human-viewable tabs
  windowed from the start, or recreate a tab when a person attaches a view.

**Host duties.**

- Add one `CALayerHost` with the id, sized to the view.
- Send the view's screen rectangle and scale when they change.
- Send visibility.
- Forward input as today, with wheel phases.
- No receive port, no IOSurface handling, no frame thread.
- Napdock's helper relay of frames would go away. The helper passes one
  number to the app instead.

**Security.**

- Hosting needs only the number.
  - A separate process started by the shell, unrelated to the engine and
    told only the id, showed the page live.
  - Two hosts showed the same context at once.
  - The ids are 32-bit and look random (e.g. 48677549, 4247658184), not
    sequential.
  - Not tested: a different user or login session, and hosting from an App
    Sandbox process. Chromium relies on both ends being in the same GUI
    session.
- A host can't read the pixels.
  - `-[CALayer renderInContext:]` on the hosting layer tree drew none of the
    remote content: 0 of 480,000 pixels differed from the host's own
    background.
  - Reading them needs Screen Recording permission, as for any window.
- So the id is a bearer capability to *display* a page. It needs the same
  care as today's port name:
  - give it only to the authenticated `host` role over the session socket,
    never to agents;
  - revoke it on `view.detach`, which the engine-owned context makes
    possible (blank the inner host, or drop the outer context).
- A leaked id plus Screen Recording permission would let a process watch a
  page nobody has on screen. That's a reason to revoke on detach and on
  `view.visible false`.

## What it takes

Engine:

- A windowed (Alloy) browser per viewable page in an ordered-out
  `NSWindow` subclass with `isKeyWindow` overridden.
- An engine-owned `CAContext` per view, with the contextId found under
  `RenderWidgetHostViewCocoa`.
- Native `NSEvent` injection for keys, wheel and IME.
- Window placement for scale and popups.
- `setHidden:` for visibility.
- The activation policy must allow windows: the probe used
  `NSApplicationActivationPolicyAccessory`; the engine uses `Prohibited`
  outside Chrome window mode.

The large open part is everything that reads OSR frames today:

- recordings, streaming, the agent's screenshots and `view.screenshot`;
- for windowed pages these need DevTools capture, a CopyOutputRequest, or a
  hybrid where only person-viewed tabs are windowed.

Also not tested:

- whether a CEF windowed browser keeps working with zero on-screen windows
  over hours;
- drag and drop into the host;
- accessibility, since the AX tree lives in the engine's hidden window.

## Reproduce

```bash
cd native/spikes/remote-layer
ENGINE_BUILD=$HOME/Desktop/suitecut/.suitecut/kit-engine-build \
CEF_ROOT=$HOME/Desktop/suitecut/.suitecut/cef-official-sdk OUT=/tmp/rl ./build.sh
/tmp/rl/host --engine=/tmp/rl/probe.app/Contents/MacOS/suitecut-browser \
  --mode=windowed --test=latency --count=40 --input=key -- \
  --probe-profile=/tmp/rl/profile --url=file://$PWD/pages/toggle.html \
  --window=orderedout --disable-renderer-backgrounding --disable-background-timer-throttling
```

The test pages are in `pages/`. In windowed mode keys go in as native events. `--test`
is `latency`, `fps` or `idle`. Host commands on stdin: `host-resize`,
`host-move`, `host-shot`, `host-cover`, `host-mini`, `host-render`. The rest
are passed to the probe: `click`, `key`, `wheel`, `resize`, `window …`,
`window-at`, `view-hidden`, `navigate`, `js`, `dump`.
