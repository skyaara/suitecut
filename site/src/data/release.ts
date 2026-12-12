/** The current release, as CHANGELOG.md describes it. Keep the two in step. */
export const release = {
  version: '0.1.2',
  name: '0.1.2 alpha',
  platform: 'macOS ARM64 (Apple silicon)',
  /** The day the public archives went onto the GitHub pre-release. */
  published: '2026-12-12',
  /** The GitHub pre-release that carries the public archives and SHA256SUMS. */
  url: 'https://github.com/skyaara/suitecut/releases/tag/native-v0.1.2',
} as const

export interface Archive {
  name: string
  holds: string
  needs: string
  /** Whether the archive is cleared for public release, or held. */
  publicRelease: 'Yes' | 'Held'
}

export const archives: readonly Archive[] = [
  {
    name: `SuiteCutClient-${release.version}-macos-arm64-shared`,
    holds:
      'The C++20 SDK and C ABI as a shared library, with suitecut-native-control, the agent skill and CMake exports',
    needs: 'macOS 14',
    publicRelease: 'Yes',
  },
  {
    name: `SuiteCutClient-${release.version}-macos-arm64-static`,
    holds: 'The same as a static library',
    needs: 'macOS 14; the program that links it supplies OpenSSL 3.5 or newer',
    publicRelease: 'Yes',
  },
  {
    name: `suitecut-embed-kit-${release.version}-macos-arm64`,
    holds:
      'The signed embed kit: suitecut-browser.app on official CEF 156.0.30, without proprietary codecs, and suitecut-session',
    needs: 'macOS 14',
    publicRelease: 'Yes',
  },
  {
    name: `SuiteCutRuntime-${release.version}-macos-arm64`,
    holds:
      'Everything in one folder: the SDK, the command line with a Suitecut launcher, the engine on official CEF 156.0.30 and an LGPL FFmpeg, with its source, for recording',
    needs: 'macOS 14',
    publicRelease: 'Yes',
  },
]

/**
 * Results of the recording checks on macOS ARM64, as measured for the 0.1.1 release. They are not
 * 0.1.2 measurements: say "measured for the 0.1.1 release" wherever a page quotes them.
 */
export const recordingChecks = {
  mp4: '12 of 12 cases passed, up to 3840×2160 at 120 FPS with 120 distinct frames per second',
  webm: '12 of 12 cases passed, with audio opening within 30 ms; software VP9 kept 71 distinct frames per second at 3840×2160',
} as const
