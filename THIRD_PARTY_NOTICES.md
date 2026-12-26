# Media tools

suitecut source is licensed under MIT. FFmpeg and FFprobe are separate programs
with their own licenses. SDK-only archives do not include them.

The macOS **full-runtime** archive includes FFmpeg 9.0.2 and ffprobe, built by
`scripts/build-runtime-ffmpeg-macos.py` from the sources pinned in
`native/browser/macos-ffmpeg.json`, with libvpx 1.17.0 (BSD-3-Clause), opus
1.6.1 (BSD-3-Clause) and OpenSSL 3.5.9 (Apache-2.0). It enables no GPL or
nonfree component, so the tools are licensed LGPL-3.0-or-later. The archive
carries the unmodified FFmpeg source tarball in `share/src/`, and the build
configuration and the FFmpeg, libvpx and opus licences in
`share/doc/SuiteCutRuntime/media/`.

The Linux full runtime's FFmpeg is pinned separately in
`native/client/tools/full-runtime-media.json`. Those third-party builds (9.0.2)
enable GPL components, including libx264. Preserve the applicable upstream
licenses and fulfill their corresponding-source obligations if you
redistribute them in your own application or container image.

- FFmpeg license information: https://ffmpeg.org/legal.html
- FFmpeg 9.0.2 source: https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz
- Linux build recipes and source information: https://github.com/BtbN/FFmpeg-Builds
- Pinned archive URLs and SHA-256 hashes: native/client/tools/full-runtime-media.json

Third-party libraries in those builds may carry additional notices; consult the
build providers' source and license information.

# Native browser

CEF and Chromium binaries retain their upstream licenses and third-party notices.
The native CMake build copies the SDK LICENSE.txt and CREDITS.html into the output
as CEF-LICENSE.txt and CEF-CREDITS.html. Preserve both when redistributing native
artifacts. The tested SDK version and archive checksum are recorded in
native/browser/cef-build.json.

- CEF project and license: https://github.com/chromiumembedded/cef
- CEF binary SDKs: https://cef-builds.spotifycdn.com/index.html
- Native build and API documentation: native/browser/README.md

The optional test-only CEF upstream harness downloads unchanged parser/string
tests from the pinned CEF revision and GoogleTest 1.17.0 under BSD-3-Clause.
It retains CEF-LICENSE.txt and GoogleTest's LICENSE in its ignored run directory,
with source URLs and hashes in manifest.json. These test dependencies and
upstream test files are not included in the package's runtime.

The native I420 path statically links libyuv (BSD-3-Clause). Its revision and
archive SHA-256 are pinned in native/browser/libyuv-build.json. The native build
copies its LICENSE into the bundle as libyuv-LICENSE.txt; retain it in releases.
Upstream: https://chromium.googlesource.com/libyuv/libyuv/

The engine and the client link OpenSSL (Apache-2.0). On Linux it is the host's; the
macOS releases link it statically, built from the source pinned in
`native/browser/macos-kit-deps.json`. The client also links zlib (zlib license).
Retain their license and notices when distributing them with a native binary.
Upstream: https://www.openssl.org/source/license.html and https://zlib.net/zlib_license.html
