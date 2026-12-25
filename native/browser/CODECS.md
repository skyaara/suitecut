# Native browser playback codecs

**macOS arm64 is the platform for proprietary-codec playback.** Its pinned SDK is a codec-enabled build of CEF 156.0.30 (below) and plays H.264, AAC and HEVC. Use macOS for anything that needs them.

To get that SDK, run `python3 scripts/fetch-cef-sdk.py --pin macosarm64 --dest <new folder>`. It downloads the archive pinned in [`cef-build.json`](cef-build.json), checks its SHA-256 and extracts it.

What each macOS artifact carries:

- The published 0.1.2 runtime archive and embed kit both carry the official CEF build, so neither plays H.264, AAC or HEVC ([release record](../../docs/releases/0.1.2-alpha.md)).
- The release workflow (`.github/workflows/release.yml`) now packages the runtime archive with `--cef official` and the embed kit with `--cef codecs`. A kit it builds plays H.264, AAC and HEVC; a runtime archive it builds does not.
- A source build on macOS arm64 uses the pinned codec SDK and plays them.

`scripts/package-embed-kit-macos.py` has packaged the codec build by default since 2026-12-08. Sites such as Twitch need these codecs. The codec build is a third-party build with no codec patent licence: shipping it is the same position as Electron apps, which ship these decoders by default. `scripts/package-embed-kit-macos.py --cef official` packages the official archive instead (`macosarm64Official` in [`cef-build.json`](cef-build.json)), with no H.264, AAC or HEVC, for a vendor that wants no proprietary decoders. See [docs/embedding/embed-kit-macos.md](../../docs/embedding/embed-kit-macos.md).

The official Linux CEF156 runtime lacks H.264/AAC playback, and no Linux codec build is planned for now: building from source needs a very large host (see below), and no CEF156 Linux codec prebuilt exists. Recording and publishing use a separate FFmpeg encoder and do not add browser decoders.

## Common web codec profile

[`cef-codecs.json`](cef-codecs.json) pins a Linux x86-64 profile for CEF **156.0.30+g6028375+chromium-156.0.8078.96**, with its Chromium/FFmpeg source revisions, relevant source hashes and GN options. It has never been built. The essential decoder options are:

```gn
proprietary_codecs = true
ffmpeg_branding = "Chrome"
```

The profile retains software VP8/VP9, AV1 and common audio paths, and includes HLS/MPEG2TS parsers. Native HLS behavior still needs separate playback acceptance. It does not force platform-only codec flags.

A source build uses CEF's own `automate-git.py` at the revision [`cef-codecs.json`](cef-codecs.json) pins, with its GN options in `GN_DEFINES`, then `cef/tools/make_distrib.py --ninja-build --x64-build --minimal`. It needs a conservative **500 GiB free disk / 64 GiB RAM** host; this is a provisioning policy, not a measured minimum. Any resulting SDK must be checked against the version pin (CMake enforces it) and tested with real playback before use.

## macOS arm64: third-party CEF 156.0.30 prebuilt

On 2026-11-19 the [OpenArch `cef-156.0.30-codecs`](https://github.com/dpfaffenbauer/OpenArch/releases/tag/cef-156.0.30-codecs) minimal distribution was checked: `cef_binary_156.0.30+g6028375+chromium-156.0.8078.96_macosarm64_minimal.tar.bz2`, 135,597,207 bytes, SHA-256 `d9bcb24c64284be28dfd5ed99961fd2aa562308bad2d0ad79217fdec18542dcc`. It is built on GitHub Actions with `proprietary_codecs=true` and `ffmpeg_branding="Chrome"`; HEVC decodes through VideoToolbox. It is not an official CEF build and carries no codec patent licence.

It has been the pinned macOS arm64 SDK (`macosarm64` in [`cef-build.json`](cef-build.json)) since 2026-11-19. suitecut was built against it and checked with real playback cases beside the stock 156.0.7 build:

| Case | Stock 156.0.7 | OpenArch 156.0.30 |
| ---- | ------------- | ----------------- |
| H.264-only MP4 | unsupported | plays |
| H.264/AAC MP4 | unsupported | plays |
| H.264/AAC MediaSource | unsupported | plays |
| AAC-only | unsupported | plays |
| HEVC-only MP4 | unsupported | plays |
| VP8/Opus, VP9/Opus (file and MediaSource), MP3, WAV, Ogg/Opus, FLAC | play | play |
| VP8/Vorbis, AV1/Opus, Ogg/Vorbis | not generated: local ffmpeg lacks the encoders | not generated |

Every generated case passed on the codec build (12/12; stock 7/12).

## Prebuilt distributions and limits

The official [CEF build index](https://cef-builds.spotifycdn.com/index.html) offers standard/minimal/client/tools variants, without a separate proprietary-codec selection. There is no runtime command that turns missing decoder code on. [Third-party codec-enabled prebuilts exist](https://github.com/ashwardy/loopy-cef-builds/releases), but the checked Linux artifacts use older CEF154/152 versions. For macOS arm64, CEF156 codec-enabled prebuilts exist as of November 2026: OpenArch 156.0.30 (checked above) and amenophis/cef-codecs `cef-156.0.7-codecs`, which was built on the maintainer's own machine without public logs (not checked). No CEF156 codec-enabled Linux or Windows artifact was found. Changing the version or mixing libraries is not part of this build profile.

This is deliberately a **common web codec profile**, not "all codecs." On this Chromium pin, the software FFmpeg video adapter and security allowlist accept H.264 only; VP8/VP9 and AV1 have separate implementations. HEVC, Dolby/DTS, ALAC and various legacy formats require additional adapter/demuxer/decoder integration or an actual platform decoder. Setting their platform flags can advertise support without supplying a working Linux decoder.

Widevine/DRM components and licenses are separate from codec flags. This profile does not provide a CDM, certify HDR/profile combinations or establish hardware decode throughput.
