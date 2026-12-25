# suitecut

suitecut is a Chromium browser runtime built on CEF. Programs control it from
C++, C, a command-line tool or MCP, and native apps embed its pages in their own
windows. Everything that ships is native code; Node.js runs only the benchmark harness
and one engine check.

suitecut is alpha. The current published version is 0.1.2, a pre-release for
macOS arm64 only, on the [releases page](https://github.com/skyaara/suitecut/releases).
Its runtime archive has a `bin/suitecut` launcher that starts the command-line
tool on the bundled engine. The website is <https://suitecut.dev>.

The earlier Node.js package (recording, narration and rendering, the
`@suitecut/browser-control` and `@suitecut/shared-browser` npm SDKs, and the test
runner) is kept on the `archive/node` branch. It is not developed further.

## What's here

| Path                      | Contents                                                                                                 |
| ------------------------- | -------------------------------------------------------------------------------------------------------- |
| `native/browser/`         | The CEF engine, `suitecut-browser` ([README](native/browser/README.md))                                  |
| `native/client/`          | C++20 client SDK, versioned C ABI, `suitecut-native-control` CLI and MCP server, macOS embed kit         |
| `native/shared/`          | CEF-free DOM and ARIA helpers shared by the engine and the Chrome and Firefox backends                   |
| `model-checking/`         | Checkers that give the engine every order of Chromium's reports ([README](model-checking/README.md))     |
| `tests/cef/`              | Real-browser regression suite for the C++ workflows ([README](tests/cef/README.md))                      |
| `scripts/`                | Packaging, signing and runtime verification scripts in Python ([index](scripts/README.md))               |
| `docs/`                   | Build, embedding and engineering notes ([index](docs/README.md))                                         |
| `benchmarks/`             | EBA, a benchmark for browsers an agent controls ([README](benchmarks/eba/README.md)), and a leak soak    |

## Build

The engine needs the pinned CEF 156.0.30 SDK (Chromium 156.0.8078.96), libyuv,
CMake 3.21+, Ninja and a C++20 compiler. The macOS arm64 pin is a codec-enabled
build of the same CEF tag, so H.264, AAC and HEVC play there; the released macOS
runtime archive, CI and Linux x64 use the official builds, which lack them. [Build requirements](docs/building.md) and the
[engine README](native/browser/README.md#build) give the full steps.

```sh
cmake -S native/browser -B .suitecut/native-build -G Ninja \
  -DCEF_ROOT="$PWD/.suitecut/cef-sdk" -DLIBYUV_ROOT="$PWD/.suitecut/libyuv" \
  -DPROJECT_ARCH=arm64 -DCMAKE_BUILD_TYPE=Release
cmake --build .suitecut/native-build --target suitecut-browser --parallel 2
```

The client SDK builds without CEF:

```sh
cmake --preset release -S native/client
cmake --build .suitecut/build/client-release --parallel 2
ctest --test-dir .suitecut/build/client-release --output-on-failure -L unit
```

## Control the browser

From the command line, one session per name:

```sh
suitecut-native-control --session demo --backend cef --browser /absolute/path/to/suitecut-browser open https://example.com
suitecut-native-control --session demo snapshot
suitecut-native-control --session demo fill e12 'Ada'
suitecut-native-control --session demo click e15
```

`suitecut-native-control --backend cef --browser /absolute/path/to/suitecut-browser --mcp`
runs the same tools as an MCP server. Without `--backend cef` the tool treats
`--browser` as an installed Chrome or Chromium. From C++, `SimpleAgent` offers `observe`,
`act` and `wait`:

```cpp
#include <suitecut/simple_agent.hpp>

suitecut::AgentDriver driver(browser);
suitecut::SimpleAgent agent(driver);
auto observation = agent.call("observe", {{"boxes", true}});
auto result = agent.call("act", {{"action", "fill"}, {"ref", "e1"}, {"value", "Hello"}});
```

With `--code` the server publishes one tool, `code`, and an agent drives the
browser by writing JavaScript against the same tools
([code mode](native/client/README.md#code-mode)):

```sh
suitecut-native-control --session demo code 'await browser.act({action: "press", key: "End"}); return (await browser.read()).title'
```

The `recording` tool (`--tools media`) records the page to WebM or MP4, with
the page's sound on SuiteCut's engine.

The [client README](native/client/README.md) covers the full C++ API, the C ABI,
the Chrome/Chromium (CDP) and Firefox (WebDriver BiDi) backends, and installing
with `find_package(SuiteCutClient)`.

## Embed in a macOS app

The [macOS embed kit](docs/embedding/embed-kit-macos.md) is one folder of signed
files an app copies into its bundle: the engine app, the `suitecut-session`
service the app talks to, licences and a `kit.json` manifest. Apps copy it into
their own bundle. The [API design](docs/embedding/api-design.md) document
specifies the session protocol and C ABI.

## Verification

Engine and client checks run under CTest in their build directories. The
real-browser suite runs sixteen C++ workflows, built with the client's
`client-cef-binaries` target, against an actual engine:

```sh
python3 tests/cef --engine /absolute/path/to/suitecut-browser \
  --client-build .suitecut/build/client-release
```

CI runs the CTest checks and one of the sixteen workflows, on Linux for every pull
request and on macOS as well after a merge; see [CI and releases](docs/ci.md).

### Model checking

Chromium reports to the engine from several processes, and nothing orders what one
says against what another says. For iframes that change their process and for
network requests, [`model-checking/`](model-checking/README.md) tries those orders
against the engine's own classes, as a TLA+ model checker would against a
description of them: small cases completely, larger ones as far as time allows. It
replays recordings of real pages to show that its Chromium is like the real one, and
writes what the engine does as specs for
[iframes](model-checking/frames/SPEC.md) and
[requests](model-checking/network/SPEC.md). It runs with the engine's checks, in a build configured with
`-DSUITECUT_BUILD_BROWSER_CHECKS=ON`:

```sh
ctest --test-dir .suitecut/native-build -R 'frame-ownership|network-order'
```

## License

suitecut is [MIT licensed](LICENSE). CEF, Chromium, libyuv and other
third-party terms are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
