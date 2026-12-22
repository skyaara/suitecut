# Runtime test support

`architecture/` checks explicit source inventories, module dependency boundaries,
controller include ownership and PCH filtering. Its negative controls must fail
when an unlisted source, duplicate owner, missing fixture include or textual
`.cc` include is introduced. CTest labels these checks `native;architecture`.

`support/cef_library.h` loads the pinned CEF library for focused value/protocol
fixtures on macOS. Use `suitecut_link_cef_test` from `cmake/Tests.cmake` for these
fixtures: macOS uses CEF's dynamic wrapper, while Linux links libcef. Loading
CEF values is not evidence of a running browser or real Inspector replies.

Register a check with `suitecut_check(<name> ... SOURCES ...)`, also in
`cmake/Tests.cmake`: it builds `suitecut-<name>-test` and adds the CTest
`native-<name>`. Its comment lists the options (`CEF`, `CXX20`, `ASSERTS`,
`EXCEPTIONS`, `STRICT`, `LIBS`, `ARGS`). A check that needs anything else is
written out in `CMakeLists.txt`.

The existing focused fixtures remain near their controller headers. They
instantiate the canonical domain `.inc` adapters with controlled receipt and
callback schedules. Preserve their assertions, deadlines and physical ownership
checks when moving code. A small callback that would be stored inline in
`std::function` is useful for checking completion consumption on libc++.

`native-frame-ownership` tries every order in which Chromium's sessions can report
iframes moving between processes, replays the recordings in `frame-events/`, and
checks that the [spec generated from it](../../../docs/internals/native-frame-ownership.md)
is current. The recordings hold what the engine made of every report, and the test has
to come to the same. After a change to `page/frame_ownership.h`, rewrite the spec, and
try larger sizes than CTest does: `explore FRAMES MOVES`, or `explore FRAMES N behind`
for any number of moves with at most N of them not fully heard of. `any` allows orders
Chromium was not seen to send, `beside` puts two frames side by side, `check` makes sure
that situations taken to be the same are, and `progress` shows how far it is. A run that
never ends means that the class remembers more and more:

```sh
suitecut-frame-ownership-test native/browser/tests/frame-events docs/internals/native-frame-ownership.md --write
suitecut-frame-ownership-test explore 2 6 any
suitecut-frame-ownership-test explore 2 1 behind progress
```

`native-network-order` does the same for requests: it is given every order in which the
page, the network service, the interceptor and the browser can report them, with the
host's answers and the page's own moves in between. It uses CEF's values, so that only
the Linux build has it. `network-events/` holds the recordings, and the
[spec](../../../docs/internals/native-network-order.md) is generated too. After a change
to `network/network_controls.h` or what it is made of, rewrite the spec and search
further than CTest does. Scenes that are too large to search are walked at random, and a
walk that fails is shortened to the steps that matter:

```sh
suitecut-network-order-test native/browser/tests/network-events docs/internals/native-network-order.md --write
suitecut-network-order-test explore --limit 25000 --walks 40000 --seed 7
suitecut-network-order-test explore --only "a routed post"
```

`native-audio-failure` exercises the canonical audio-error callback with
controlled UI/capture-thread scheduling. It verifies that active errors retain
their Source until delivery, cancelable beforeunload does not hide failures,
committed/finished close retires late errors, and rejected dispatch stays fatal.
The real Song Maker example separately verifies live Web Audio and exit code zero.

Run bounded component checks and then the real-browser package:

```sh
ctest --test-dir /absolute/engine-build --parallel 1 --output-on-failure -L architecture
python3 tests/cef --engine /absolute/path/to/suitecut-browser --profile full --workers 1
```

The full runner also requires a compiled client integration build and media
tools; see [the execution guide](../../../docs/cef-regressions.md). It verifies
real outcomes, process retirement and pinned source/runtime hashes. CI runs the
harness unit tests; the full suite stays local ([CI and releases](../../../docs/ci.md)).
