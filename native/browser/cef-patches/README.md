# Isolated CEF and Chromium fixes

The ordinary suitecut build uses the pinned stock CEF library and does not apply
these patches. They are source candidates for a custom-library build and stay
isolated from the engine build. `bundle.json` pins eleven ordered patches and
all 40 touched source paths, including the exact V8 dependency.

The patches were written and checked against CEF `156.0.7+g47dbc1d+chromium-156.0.8078.17`
(CEF commit `47dbc1df023e99f006fb9e850a8d83cc19b4fdd9`, branch `8078`,
Chromium tag `refs/tags/156.0.8078.17`). The engine pin is now
`156.0.30+g6028375+chromium-156.0.8078.96` ([`cef-build.json`](../cef-build.json));
the patches have not been rebased or rechecked against it.

| Candidate | Source component | Status |
| --- | --- | --- |
| Directory enumeration | CEF Alloy | Source patch; custom library not built |
| Content-setting registry validation | CEF request context | Standalone public MIDI crash reproduced; guard patch uncompiled |
| Empty file-input selection | Chromium Blink | Source patch; custom library not built |
| Process wall time | Chromium scheduler/Inspector | Process scope only; full clocks remain open |
| Ordinary MIDI separation | Chromium permissions/Blink | Source patch; policy limits documented |
| Offscreen OOPIF raster | Chromium Blink | Candidate; child-surface synchronization unverified |
| CSS navigation retention | Chromium Inspector | Engine consumer integrated; producer lacks the required final lifecycle contract |
| JS navigation retention | V8 Inspector | Engine consumer integrated; producer lacks the required final lifecycle contract |
| WebSocket routing | Chromium Blink/Inspector | Engine page/context/worker policies integrated; custom library not built |
| Original-widget mouse receipts | Chromium browser input | Engine controller integrated behind an exact runtime probe; custom library not built |
| Widget receipt revision probe | Chromium browser protocol | Read-only supplement after the widget patch; custom library not built |

Each adjacent manifest records exact source and output hashes and limitations.
The production coverage controller requires `suitecut.coverage.final-lifecycle.v1`,
JS revision 2 and CSS revision 3. The older JS/CSS producer candidates in this
bundle do not satisfy that contract and are deliberately rejected.

The integrated original-widget mouse controller consumes the lease API only
after its exact read-only revision probe succeeds. The probe supplement must
follow the widget receipt patch; its three source postimages belong in the
bundle's final hashes. Its reply is `schemaVersion` 2 (no lease or pending
capacities). Stock CEF keeps this capability false.

Check the combined bundle against a prepared pinned checkout without modifying
its source directories:

```bash
python3 scripts/check-cef-fix-bundle.py \
  --manifest native/browser/cef-patches/bundle.json \
  --root cef=/absolute/path/to/chromium/src/cef \
  --root chromium=/absolute/path/to/chromium/src
```

The checker uses temporary source shadows and validates final combined hashes.
A pass establishes file pins and patch applicability only; compiling the vendor
code, rebuilding CEF and runtime acceptance are separate.

## CEF 156 Alloy directory enumeration repair

Status: proposed source repair; a rebuilt `libcef` is not available. The stock
binary returns a controlled directory-upload error.

The pinned Alloy browser host does not override
`content::WebContentsDelegate::EnumerateDirectory`. A genuine file-input
directory request therefore reaches Chromium's default implementation, which
cancels the original `FileSelectListener`. This affects both
`DOM.setFileInputFiles` with a directory and a native directory drop. Opening the
folder picker instead enters an upload-confirmation dialog whose view delegate is
unavailable in the offscreen host.

The patch supplies the missing Alloy delegate method and forwards the real
listener and directory path to Chromium's existing
`FileSelectHelper::EnumerateDirectory`, which enumerates natively and returns
file information and the base directory to the original input. It uses
`SELECT_NONE`, so it does not enter the folder-picker confirmation dialog. It
preserves the public CEF ABI and does not construct a `FileList`, change
`webkitRelativePath`, or transfer files from another browser.

### Exact inputs

| Input | Pin |
| --- | --- |
| CEF source commit | `47dbc1df023e99f006fb9e850a8d83cc19b4fdd9` |
| CEF branch | `8078` |
| CEF API/version | `156.0.7+g47dbc1d+chromium-156.0.8078.17` |
| Chromium checkout | `refs/tags/156.0.8078.17` |
| Platform | Linux x86-64 |
| Patch | `cef156-alloy-directory-enumeration.patch` |
| Patch SHA-256 | `830d3ce0821b66c41b0549fa124649f02f57d6940a4fea8bbf268a39c6101ccc` |
| Official pinned `automate-git.py` SHA-256 | `94d3ddd1e0d35482132f45dc101a593c9371b6eb2d8ff4af6cfe2734d2e48c6a` |

The source commit's `CHROMIUM_BUILD_COMPATIBILITY.txt` selects the Chromium tag
above, and the patch applies cleanly to that commit. The build commands below
have not been run.

### Build host and checkout

Use a Linux x86-64 host supported by Chromium (for example Ubuntu 24.04) with a
conservative budget of 500 GiB of free storage, 64 GiB of RAM and 16 CPU cores;
these are recommendations, not measured minimums. Install Python 3, Git, curl,
CMake, Ninja, a C++20 compiler and Chromium's Linux build dependencies
(`build/install-build-deps.sh`, after checkout). Do not reuse a normal suitecut
SDK or build directory.

```bash
suitecut_repo=/absolute/path/to/suitecut
cef_build_root=/absolute/path/to/large/volume/cef156-alloy-directory-build
mkdir -p "$cef_build_root"
curl --fail --location \
  https://raw.githubusercontent.com/chromiumembedded/cef/47dbc1df023e99f006fb9e850a8d83cc19b4fdd9/tools/automate/automate-git.py \
  --output "$cef_build_root/automate-git.py"
python3 - "$cef_build_root/automate-git.py" <<'PY'
import hashlib, sys
assert hashlib.sha256(open(sys.argv[1], 'rb').read()).hexdigest() == \
    '94d3ddd1e0d35482132f45dc101a593c9371b6eb2d8ff4af6cfe2734d2e48c6a'
PY
python3 "$cef_build_root/automate-git.py" \
  --download-dir="$cef_build_root" \
  --branch=8078 \
  --checkout=47dbc1df023e99f006fb9e850a8d83cc19b4fdd9 \
  --chromium-checkout=refs/tags/156.0.8078.17 \
  --no-chromium-history --x64-build --no-build --no-distrib
```

### Apply and compile

Do not rerun an updating automate command after applying the patch: updating can
restore the working tree.

```bash
cef_source="$cef_build_root/chromium/src"
export PATH="$cef_build_root/depot_tools:$PATH"
cd "$cef_source/cef"
test "$(git rev-parse HEAD)" = 47dbc1df023e99f006fb9e850a8d83cc19b4fdd9
python3 - "$suitecut_repo/native/browser/cef-patches/cef156-alloy-directory-enumeration.patch" <<'PY'
import hashlib, sys
assert hashlib.sha256(open(sys.argv[1], 'rb').read()).hexdigest() == \
    '830d3ce0821b66c41b0549fa124649f02f57d6940a4fea8bbf268a39c6101ccc'
PY
git apply --check "$suitecut_repo/native/browser/cef-patches/cef156-alloy-directory-enumeration.patch"
git apply "$suitecut_repo/native/browser/cef-patches/cef156-alloy-directory-enumeration.patch"
export GN_DEFINES='is_official_build=true is_component_build=false use_sysroot=true use_thin_lto=false symbol_level=1'
./cef_create_projects.sh
cd "$cef_source"
autoninja -C out/Release_GN_x64 -j 12 cefclient ceftests chrome_sandbox
cd "$cef_source/cef"
python3 tools/make_distrib.py \
  --output-dir="$cef_build_root/distribution" \
  --ninja-build --x64-build --minimal --no-archive
```

The GN settings create a release distribution with the public ABI of the pinned
CEF version and avoid ThinLTO's linker memory cost. Confirm that the generated
`args.gn` contains them and that the distribution's `include/cef_version.h` still
matches the version pin. Do not replace the ordinary pinned SDK in place.

### Verification

Build the engine into a separate directory against the rebuilt minimal
distribution, using the libyuv pin and instructions in
[`native/browser/README.md`](../README.md):

```bash
cd "$suitecut_repo"
cmake -S native/browser -B .suitecut/cef156-directory-repair-native \
  -DCEF_ROOT=/absolute/path/to/rebuilt/minimal/sdk \
  -DLIBYUV_ROOT="$suitecut_repo/.suitecut/libyuv" \
  -DPROJECT_ARCH=x86_64 -DCMAKE_BUILD_TYPE=Release
cmake --build .suitecut/cef156-directory-repair-native --parallel 4
```

Then run a real directory upload (nested and Unicode names, the original file
input, `DOM.setFileInputFiles`, `File.text()` and `webkitRelativePath`) and
confirm that native folder enumeration works. Only a successful rebuilt-library
run establishes this repair. Trusted event brand and order and relative paths do
not identify an initiating native command against out-of-band picker, drop or
raw-DevTools producers; custom-runtime verification must cover that boundary.

## Separate explicit empty-selection proposal

[Chromium 156 explicit empty file selection](chromium156-empty-file-selection.md)
contains a separate Chromium-root patch for the native empty-file command. It
retains actual chooser cancellation and native FileList/events. The custom CEF
build and its runtime verification are pending.
