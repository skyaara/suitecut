# suitecut embedded browser

The Chromium Embedded Framework (CEF) engine behind suitecut, built as the
`suitecut-browser` executable. Each launch owns a sandboxed CEF helper that can
host isolated contexts and multiple native pages. Video comes from
`CefRenderHandler::OnPaint`; audio comes from
`CefAudioHandler::OnAudioStreamPacket`. No screenshot loop, browser extension, or
exposed remote-debugging port participates in capture.

Programs drive the engine through the [C/C++ client SDK](../client/README.md).

## Runtime modules

Production code is organized into compiled `protocol/`, `runtime/`, `page/` and
`process/` modules, with private controller fragments grouped by domain. See
[architecture and ownership](ARCHITECTURE.md) and the
[component build requirements](../../docs/building.md). The real-browser
[CEF regression package](../../tests/cef/README.md) exercises the engine, and CI
builds it and runs its native checks on Linux and macOS
([CI and releases](../../docs/ci.md)). See
[macOS packaging and signing](../../docs/native-full-runtime-macos.md).

Pages render off screen, and frames reach clients as CPU BGRA or I420 buffers.
On macOS the engine takes CEF's shared textures (IOSurface) unless
`--suitecut-shared-texture=0` is given: it copies frames from them and passes the
surfaces to an embedding app's views. MP4 recording on macOS encodes H.264 through
VideoToolbox. Linux has no texture sharing and no hardware encoding.

## Engine modes

- A launch by the client SDK always passes `--suitecut-profile`. The engine
  then shows no window: pages render off screen.
- A launch without `--suitecut-profile`, such as opening the app from Finder,
  runs a standalone Chrome-style browser with multiple profiles
  (`process/standalone.cc`).
- `--suitecut-window-mode=chrome` shows each page as a Chrome-style window. Frame
  capture, recording and the live viewer are unavailable for those pages.
  `--suitecut-new-pages=windows` gives each new page its own window instead of a
  tab. The client refuses to pass `--suitecut-` switches through its
  `arguments` option, so these are for direct launches.
- The client's `headless` option and the CLI's `--headed` flag do not show a
  window on the engine. `--suitecut-headless=1` only selects the display-free
  Ozone platform and software GL on Linux, and cancels favicon requests.
  `--headed` shows a window only on the Chrome and Firefox backends.

## Build

For browser media playback, see [codec-enabled CEF builds and actual playback acceptance](CODECS.md).
The official Linux SDK below does not provide H.264/AAC decoding, and no Linux
codec build is planned; use macOS arm64, whose pinned SDK is a codec-enabled build
of the same CEF tag, for H.264, AAC and HEVC playback. Output FFmpeg
encoders and browser input decoders are separate.

Use CEF **156.0.30+g6028375+chromium-156.0.8078.96 stable**, CMake 3.21+, Ninja, and a C++20
compiler. [`cef-build.json`](cef-build.json) pins two minimal binary SDKs by URL,
byte length and SHA-256; verify the archive against that checksum before extracting it:

- Linux x64: the official archive from [CEF's build distribution](https://cef-builds.spotifycdn.com/index.html).
- macOS arm64 (`macosarm64`): the third-party
  [OpenArch codec build](https://github.com/dpfaffenbauer/OpenArch/releases/tag/cef-156.0.30-codecs)
  of the same tag, with H.264, AAC and HEVC playback. It is not an official CEF
  build and carries no codec patent licence; see [CODECS.md](CODECS.md).

Keep SDKs and outputs outside source control (for example under `.suitecut/`).
CMake rejects an SDK whose CEF version differs from this pin.
Builds do not silently fetch or update Chromium. Both 156.0.30 archives are
checksum-verified.

Fetch the exact [libyuv Git commit](libyuv-build.json) into `.suitecut/libyuv`.
Gitiles-generated source archives vary in metadata between requests, so their
compressed SHA-256 is not a stable pin. Git verifies the fetched objects; check
that `rev-parse HEAD` matches the pinned commit. libyuv supplies SIMD color
conversion for I420 and is linked statically.

The original CEF parser and string tests have a separate Linux harness:

```sh
python3 scripts/verify-cef-upstream.py \
  --cef-root .suitecut/cef-sdk \
  --cef-wrapper .suitecut/native-build/libcef_dll_wrapper/libcef_dll_wrapper.a
```

It requires Python 3.12+ and CMake, checks pinned source checksums, retains the
original assertions and upstream licenses, and records exact inputs and GoogleTest
results under `.suitecut/cef-upstream/runs/`. This validates CEF URL, JSON and
string behavior; browser-action conformance needs the separate automation suites.

```sh
git init .suitecut/libyuv
git -C .suitecut/libyuv fetch --depth=1 https://chromium.googlesource.com/libyuv/libyuv 7c85a3a0820fab29abb502c207d8b9a394e352cc
git -C .suitecut/libyuv checkout --detach FETCH_HEAD
git -C .suitecut/libyuv rev-parse HEAD
```

On Linux x64, build with:

```sh
cmake -S native/browser -B .suitecut/native-build -G Ninja \
  -DCEF_ROOT="$PWD/.suitecut/cef-sdk" \
  -DLIBYUV_ROOT="$PWD/.suitecut/libyuv" \
  -DPROJECT_ARCH=x86_64 -DCMAKE_BUILD_TYPE=Release
cmake --build .suitecut/native-build --target suitecut-browser --parallel 2
```

On macOS ARM64, use the corresponding macOS SDK of the same CEF version:

```sh
cmake -S native/browser -B .suitecut/native-build -G Ninja \
  -DCEF_ROOT="$PWD/.suitecut/cef-sdk" \
  -DLIBYUV_ROOT="$PWD/.suitecut/libyuv" \
  -DPROJECT_ARCH=arm64 -DCMAKE_BUILD_TYPE=Release
cmake --build .suitecut/native-build --target suitecut-browser --parallel 1
```

The CMake bundle includes the CEF framework, sandbox helper apps, CEF license, and
Chromium credits. Keep the complete `.app` together. Local builds use the shared
signing policy, which defaults to ad-hoc signing on an unconfigured host. Pin a
fixed certificate for repeated certificate-backed builds. Distribution requires
separate notarization and platform qualification; local compilation alone does
not establish those gates.

Linux also needs Chromium's runtime dependencies. Set `headless: true` in native
launch options for display-free software rendering; the sandbox stays enabled.
Native HTTP additionally requires libcurl 7.88 or newer and its development
package (`libcurl4-openssl-dev` on Debian), plus libpsl headers and library
(`libpsl-dev` on Debian; `libpsl` on macOS). CMake checks these dependencies;
the independent API cookie policy uses curl's native URL punycode API and the
actual public-suffix list. Associated/page request contexts use the genuine CEF
cookie store. Independent API contexts use a native cookie jar; their backing CEF
contexts still own actual origin storage.
Native credential generation/import additionally requires OpenSSL 3 Crypto and
its development package (`libssl-dev` on Debian; `openssl@3` on macOS). CMake
checks the version and links the native credential controller to Crypto.

Native HTTP content validation requires zlib and Brotli development libraries
(`zlib1g-dev` and `libbrotli-dev` on Debian; `zlib` and `brotli` on macOS).
CMake links these explicitly. Brotli's encoder is used only by the content
validation component test; the browser uses its decoder. Native validation
sets no memory, decoded-size or encoding-chain limit of its own, and checks the
owning HTTP operation's original deadline. Incomplete HTTP framing retains the actual
libcurl/OS result; incomplete compressed representations produce a native
validation diagnostic without inventing an observed curl error code. A genuinely
successful HTTP transfer carrying zero representation octets remains empty when
supported encoding metadata is present. Nonempty compressed data must reach its
codec's terminal state; a zero Content-Length alone cannot bypass HTTP framing,
header validation, cancellation or the original deadline.

The macOS example requires the
corresponding macOS ARM64 SDK of exactly the same CEF version, with its own
archive checksum; the Linux archive cannot be used on macOS.
Windows configuration deliberately fails until its sandbox and packaging are
implemented. Do not work around platform problems by disabling the sandbox.

## Memory and backpressure

CEF callbacks never wait for pipe writes. The native writer retains one pending
video frame per page, which a newer frame replaces, and queues audio and control
packets whole; a stalled consumer causes video replacement but no audio or event
eviction, so memory grows until the host reads. Commands, results and packet
headers have no size limit of suitecut's own. Intake only waits: while 64
commands are queued or 128 replies await the pipe, and while unread events exceed
65,536 or 64 MiB (an empty backlog accepts any size).

The native publisher retains a queue of genuine timestamped pictures for
causal selection, including held and in-flight images. Picture payloads and
queued PCM have no size limit of suitecut's own. Audio-enabled output defaults to a
120 ms capture buffer and independent 20 ms PCM scheduling; complete video slots
add their interval closure delay. Original startup/stop deadlines and the
`maxWriteLagMs` pipe lag limit stalled encoders. suitecut does not limit the
number of active publishers. CEF
surfaces, FFmpeg memory and separately retained SDK frames are additional.


## IPC protocol v1

The executable reads newline-delimited UTF-8 JSON on stdin, with no per-command size limit.
Every command has `version: 1`, a positive integer `id`, and `command`:

```json
{"version":1,"id":1,"command":"navigate","url":"https://example.com"}
{"version":1,"id":2,"command":"devtools","method":"Runtime.evaluate","params":{"expression":"document.title","returnByValue":true}}
```

EOF requests graceful browser shutdown. Stdout is exclusively binary IPC:
four-byte little-endian JSON-header length, header bytes, then exactly `bytes`
payload bytes. All headers include `version`, `type`, and `bytes`.

| Type       | Header fields                                              | Payload                                        |
| ---------- | ---------------------------------------------------------- | ---------------------------------------------- |
| `ready`    | `timestampMs`, `cefVersion`                                | none                                           |
| `frame`    | `timestampMs`, `width`, `height`, `pixelFormat`, `dropped` | tightly packed BGRA8 or contiguous I420 planes |
| `audio`    | `timestampMs`, `frames`                                    | interleaved stereo PCM s16le                   |
| `response` | `id`, `ok`, optional `error`                               | optional JSON DevTools result                  |
| `error`    | `error`                                                    | none; source is no longer reliable             |

Native timestamps are milliseconds from process start. Audio presentation time
is anchored against callback receipt time. Unknown versions and malformed
lengths are fatal; consumers must not attempt to resynchronize a corrupt stream.
Stderr is drained without forwarding page URLs or browser diagnostics into reports.

## Open-source distribution

SuiteCut's source is MIT licensed. CEF and Chromium retain their own licenses and
third-party notices. SDK binaries are not committed.
libyuv retains its BSD-3-Clause license. Keep `CEF-LICENSE.txt`, `CEF-CREDITS.html`,
and `libyuv-LICENSE.txt` in any native binary distribution.

The HTTP/1 surplus parser examines only raw incoming bytes actually observed
past an agreed Content-Length, with no transfer encoding or bodyless method or
status. The native libcurl framing length/version must agree; folded/ambiguous
headers disable that parser. A real parser failure aborts through curl's native
write/progress callbacks so its connection cannot enter the idle pool. It does
not wait for unseen bytes, log raw messages, or relabel orderly EOF as reset.
Header continuations extend only their actual preceding field; derived cookie
metadata commits complete field values after the real header section ends.

Default native builds leave component-check executables out of `all`. Explicit
check targets still work; `-DSUITECUT_BUILD_BROWSER_CHECKS=ON` includes them in
the default build.

Custom-library candidates stay [isolated](cef-patches/README.md); ordinary builds do not apply or activate them. Backend-dependent features are enabled only when the actual protocol contract is present; see
`docs/internals/cef-issues/README.md`. The stock library remains unchanged.

## macOS geolocation fallback

Chromium 156 on macOS (`GeolocationPermissionContextSystem`) turns a granted
geolocation content setting into BLOCK while macOS denies location to
suitecut-browser or Location Services is off, so `grantPermissions` plus
`emulate_geolocation` would report "User denied Geolocation". Chrome automation
avoids this with DevTools permission overrides, but `Browser.setPermission`
cannot find a CEF request context's profile ("Failed to find browser context
for id"; CEF contexts are unique off-the-record profiles that
`DevToolsBrowserContextManager` doesn't know). This is CEF issue
[#4379](https://github.com/chromiumembedded/cef/issues/4379), reproduced in
cefclient 158.0.6 with `--request-context-per-browser`, so a CEF upgrade alone
does not help.

So, only in that state (a geolocation grant in the context, an emulated
position, and CoreLocation reporting denied or restricted), each page session
adds a JavaScript fallback with `Page.addScriptToEvaluateOnNewDocument`
(`runImmediately`), in every frame of the page and its out-of-process frames,
before page scripts. It answers `navigator.geolocation.getCurrentPosition`,
`watchPosition` and `clearWatch`. The answers are `GeolocationPosition`s with
`maximumAge`/`timeout` handling, and watchers see position updates. Clearing
the emulation reports POSITION_UNAVAILABLE to watchers; revoking the grant
reports PERMISSION_DENIED. `navigator.permissions.query({name:"geolocation"})`
reports `granted` for granted top-level origins. Patched members keep their
attributes and a native `toString`. Ungranted origins, invalid calls and every
state without the fallback reach the native implementation. Clearing the
emulation or the grant removes the script. When macOS allows location, or its
answer is not yet determined (the engine answers that prompt from the grant),
nothing is installed and the native path is unchanged. Workers have no
`navigator.geolocation`; their `permissions.query` stays native. The decision
and installer are `context/context_geolocation_fallback.{h,cc}`, and
`SUITECUT_GEOLOCATION_SYSTEM_STATUS=denied` stands in for the OS answer in
tests. Once CEF #4379 is fixed and `Browser.setPermission` reaches a context's
profile, a per-context permission override should replace the fallback and the
fallback should be removed.

## Automatic background workers

The engine sizes its shared background worker pool from usable CPU capacity
and effective memory limits. The default CPU share is half the usable capacity,
with at least one worker. A stack-reservation allowance of 1/64 of detected
memory can reduce the worker target further, using the platform's default
thread stack size. At least one worker remains available on tight limits.
These are explicit default policies, not a guarantee of optimal throughput.
There is no fixed four-worker ceiling. No SDK thread-count setting is required.

Linux queries affinity and ancestor cgroup v1/v2 CPU and memory limits. macOS
queries active CPUs, RAM, and pthread defaults. The Windows policy queries CPU
groups/affinity, queryable job CPU/memory limits, physical RAM, and the executable
stack reservation. Unavailable queries fall back to available platform data.
Configured limits are sampled at pool construction; this is not a live resource
pressure controller.

Workers start only when jobs arrive and are reused across subsequent jobs.
Accepted work is never refused for being busy; it queues until a worker is free.
Thus a four-CPU, 16-GiB environment uses two workers, while larger environments
can scale beyond that. Thread creation
failure preserves accepted work on existing workers; failure to create even the
first worker rejects admission. Diagnostics count thread-start failures.
Shutdown drains accepted work and releases captured owners before retiring
physical reservations. Screenshot processing, HAR files, trace previews and
sources, and context video preparation already submit through this shared pool.
Dedicated transport, media, and Chromium threads retain their own lifetimes;
the shared pool limit is not a cap on the complete Chromium process tree.
The stack allowance does not bound task buffers or total browser RSS, and the
queue of accepted jobs has no length limit.

Diagnostics expose `nativeTraceBackgroundWorkerLimit` and
`nativeTraceBackgroundWorkers`, plus `nativeTraceBackgroundCapacity` and
`nativeTraceBackgroundWorkerStartFailures`. The independent-read window example
is optional application-level concurrency and does not control these threads.

`native-worker-budget` and `native-trace-background` check this component without CEF.
Windows CEF packaging/sandbox and the native client's Windows transport remain unimplemented.
Linux runtime checks do not establish complete macOS application support.
