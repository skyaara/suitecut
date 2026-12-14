# Continuous integration and releases

Four GitHub Actions workflows live in `.github/workflows/`.

| Workflow       | Runs on                                              | What it does                                                                                                                                                                                                                              |
| -------------- | ---------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ci.yml`       | every push to `main` or `native`, every pull request | Site and tooling checks; the client SDK in Release and with ASan/UBSan on Linux x64, and in Release on macOS arm64; the CEF engine, its native checks and one real-browser regression case on both. Pull requests run the Linux jobs only |
| `ci-retry.yml` | a CI run that ends failed or cancelled               | Re-runs it when every failed job was cancelled for lack of a runner, at most three times                                                                                                                                                  |
| `release.yml`  | a pushed `native-v*` tag, or by hand                 | Builds, signs, notarizes, verifies and packages every archive; a tag also creates a **draft** pre-release                                                                                                                                 |
| `site.yml`     | a push to `main` that changes the site               | Builds the site and deploys it to the Cloudflare Pages project `suitecut`                                                                                                                                                                 |

Runners are GitHub's `ubuntu-24.04` (x64) and `macos-26` (arm64).

Hosted macOS runners are scarce: a macOS job can wait, then be cancelled with "The
job was not acquired by Runner". So pull requests run only the Linux jobs, and the
macOS jobs run on pushes to `main` and `native` and on hand runs (Actions > CI >
Run workflow, which also checks a branch on macOS before merging). A macOS-only
break therefore shows up on `main` after the merge.

`ci-retry.yml` re-runs the failed jobs of a CI run when each of them was cancelled
for lack of a runner. It waits 10, 20 and then 30 minutes before the three re-runs
it allows, and leaves alone a run with a real failure, one cancelled by a newer push
and one that is no longer its branch's latest. `timeout-minutes` cannot help here: it
counts only once a job has a runner.

## CI

- **Site and tooling**: `pnpm format:check`, `lint`, `typecheck`,
  `site:check`, `site:build` and the CEF regression harness unit tests.
- **Client SDK**, on each OS in Release, and on Linux with
  `SUITECUT_CLIENT_SANITIZERS=ON` (gate 2); Linux covers the same code and adds
  the leak detector macOS ASan lacks. Release also installs the SDK and
  builds the outside consumer against it (gate 6), and runs 2,000 iterations of
  the control CLI fuzzer (gate 3). Linux uses the system OpenSSL; macOS uses
  Homebrew's.
- **CEF engine** with `SUITECUT_BUILD_BROWSER_CHECKS=ON` and its CTest checks
  (gate 4). Linux uses the official `linux64` SDK, Clang 18, system libraries and Xvfb;
  macOS uses the official `macosarm64Official` SDK and the static libraries from
  `scripts/build-embed-kit-deps-macos.py`, cached by their pin.
  `scripts/fetch-cef-sdk.py` downloads the SDK and checks it against
  `native/browser/cef-build.json`. The job then builds the client's
  `suitecut-native-cef_saved_profiles` and runs the regression case
  `cpp.saved-profiles` against that engine through `python3 tests/cef`, so
  saved profiles are checked in a launched browser on both systems. A failed
  run keeps its evidence directory as an artifact.

The rest of the CEF regression suite (gate 5) and the recording checks stay
local: they need more time and steadier timing than hosted runners give.

CI runs CTest with `-LE local-only`. That label marks checks that stay on
developer machines, which a plain `ctest` still runs:

- the real-time media checks (`native-media-pipeline`,
  `native-recording-controls`, `native-recording-automatic-fast-close`, and on
  Linux `native-stream-pipeline`, `native-streaming-controls`,
  `native-stream-reconnect`), which pace frames by the wall clock and flake on
  shared runners;
- `client_layout_negative_controls` and
  `native-runtime-layout-negative-controls`, which test the layout checkers
  rather than the code (the layout checks themselves still run).

Label a check `local-only` only when it is flaky on hosted runners or checks
tooling rather than the product; fuzzers and slow checks stay in CI.

## Releasing

1. Set the version in `native/client/CMakeLists.txt`, update `CHANGELOG.md`
   and the release record, and merge.
2. Push an annotated tag `native-v<version>` on that commit. The workflow
   refuses a tag that does not match the version.
3. The macOS job repeats the candidate recipe: static libraries and the LGPL
   FFmpeg from scratch, the engine twice (with the official CEF SDK for the
   runtime archive, and with the codec SDK, the `macosarm64` pin, for the embed
   kit), the static and shared clients with their tests, the runtime, SDK and
   embed kit archives
   (gates 7 and 8), the build-path check and strict signature checks after
   extraction. The Linux job builds, tests and archives the static and shared
   SDKs and builds a consumer against each.
4. The draft job checks the hashes and creates a draft pre-release with every
   archive and one `SHA256SUMS`. Review the draft, replace the generated notes
   with the release notes, and publish it by hand.

Running the workflow by hand (Actions > Release > Run workflow) builds the same
archives as workflow artifacts, kept for 30 days, without creating a release.
A hand run from `main` enters the `release` environment and signs like a tag;
a hand run from any other branch signs ad hoc, which is fine for testing but not
for publishing. A tag push without the certificate fails. GitHub only offers
Run workflow for a workflow file that is on the default branch (`main`); until
it is there, a dry run needs a temporary push trigger on a throwaway branch.

The site workflow deploys only from `main`. A run from any other branch builds
the site and stops there.

## Secrets

The Apple secrets go in the `release` environment (Settings > Environments >
release > Environment secrets), not in the repository secrets. That environment
accepts only `native-v*` tags and `main`, and waits for a required reviewer
(`skyaara`) before the macOS job starts and can read them. Only the macOS job of
a tag or of a hand run from `main` names it, so CI, branch runs and pull requests
from forks never see the signing key. The Cloudflare secrets go in the
`production` environment or the repository secrets; `site.yml` deploys only from
`main` either way.

| Secret                       | Used by       | Value                                                                                                  |
| ---------------------------- | ------------- | ------------------------------------------------------------------------------------------------------ |
| `MACOS_CERTIFICATE_P12`      | `release.yml` | The Developer ID Application certificate and private key exported as `.p12`, base64 encoded            |
| `MACOS_CERTIFICATE_PASSWORD` | `release.yml` | The password chosen when exporting the `.p12`                                                          |
| `APPLE_API_KEY_P8`           | `release.yml` | An App Store Connect API key (`.p8`, Developer access is enough), base64 encoded; enables notarization |
| `APPLE_API_KEY_ID`           | `release.yml` | That key's ID                                                                                          |
| `APPLE_API_ISSUER_ID`        | `release.yml` | The issuer ID shown above the keys list                                                                |
| `CLOUDFLARE_API_TOKEN`       | `site.yml`    | A token with Cloudflare Pages: Edit for the account                                                    |
| `CLOUDFLARE_ACCOUNT_ID`      | `site.yml`    | The Cloudflare account ID                                                                              |

Base64 encode a file for a secret with `base64 -i certificate.p12 | pbcopy`.
The release job builds and tests everything first, from freshly downloaded and
hash-checked SDKs (it restores no cache CI could have written). Only then does it
import the certificate into a temporary keychain, sign with
its fingerprint through `SUITECUT_MACOS_SIGN_IDENTITY`, store the API key as
the notarytool profile `suitecut-ci` in that keychain, and delete the keychain
at the end. Without the API key the archives are signed but not notarized.
