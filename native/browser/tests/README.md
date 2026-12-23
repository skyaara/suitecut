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

`native-frame-ownership` and `native-network-order` try every order in which Chromium
can report iframes that change their process, and requests. They live in
[`model-checking/`](../../../model-checking/README.md), with the recordings they
replay, the specs they write, and how to search further after a change.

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
