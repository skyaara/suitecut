# Native client real-browser verification

`tests/integration/real_browser.cpp` is a standalone C++ application linked only against the
native client library and ordinary C++/OS libraries. It launches the existing CEF
engine directly.

The shared `fixture.html` checks Unicode form values, genuine trusted pointer
input, checkbox and native select controls, shadow-root roles, engine-issued
observation references, actual PNG bytes, and context/page lifetimes. It includes
an input target that moves during hover and an overlay that must prevent a stale
pointer press. It checks observable page outcomes rather than successful command
acknowledgements alone.

Build the standalone client as documented in `native/client/README.md`, then run
from the repository root:

```sh
.suitecut/native-client/build/native-client-real-browser \
  --browser /absolute/path/to/suitecut-browser \
  --fixture native/client/tools/fixture.html \
  --iterations 30 --cycles 50 \
  --output .suitecut/native-client/cpp/results.json
```

## View frame benchmark (macOS)

`view_frames_bench.mm` measures a shared session's view frames the way an
embedding app receives them: it says hello as a host, opens a tab, checks a
Mach port in, attaches a view and counts what arrives. It reports fps reached,
latency from the engine receiving each paint to the message arriving
(p50/p95/p99), and the CPU the engine and its helpers used, per frame. Build it
with the command in its header, start a session that allows the page's scheme,
and pass the view's `--scale`, `--fps` and `--format` to compare them:

```sh
suitecut-session --session bench --session-dir DIR --browser ENGINE \
  --profile PROFILE --allow-schemes http,https,data start
view-frames-bench --session bench --session-dir DIR --url URL \
  --scale 1 --fps 120 --format bgra --json
```

Measure on a quiet machine: other builds and browsers move every number.

`native_input_bench.py` sends input the way an embedding app does and checks
what the page got: pointer moves at 120 Hz and in a burst, as requests,
notifications and `input.batch` (latency to the event's timestamp and to the
page's handler, and how long the host waited per event); trackpad wheel
deltas; `view.zoom`; find in page; and context and `<select>` menus. It
serves its own page, checks a Mach port in for the view and drops the
frames. Checks a session doesn't offer are skipped, so it compares an older
session too:

```sh
suitecut-session --session bench --session-dir DIR --browser ENGINE \
  --profile PROFILE --allow-schemes http,https,data start
python3 native_input_bench.py --session bench --session-dir DIR \
  --checks input,wheel,zoom,find,menus
```
