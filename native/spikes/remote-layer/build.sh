#!/bin/sh
# Builds the remote-layer spike (throwaway). The probe reuses an engine build's
# CEF framework, helper apps and libcef_dll_wrapper, so no engine rebuild is
# needed: it is copied into a clone of that bundle as its main executable.
#
#   ENGINE_BUILD=/path/to/engine/build CEF_ROOT=/path/to/cef/sdk OUT=/scratch/dir ./build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
: "${ENGINE_BUILD:?set ENGINE_BUILD to an engine build folder}"
: "${CEF_ROOT:?set CEF_ROOT to the CEF SDK that build used}"
: "${OUT:?set OUT to a scratch folder}"
mkdir -p "$OUT"
flags="-O2 -std=gnu++20 -arch arm64 -mmacosx-version-min=14.0 -fobjc-arc -fno-rtti -Wall -Wno-unused-parameter"
xcrun clang++ $flags -I"$CEF_ROOT" -I"$repo/native/browser" \
  "$here/probe.mm" "$repo/native/browser/media/surface_output.mm" \
  "$ENGINE_BUILD/libcef_dll_wrapper/libcef_dll_wrapper.a" \
  -framework Cocoa -framework QuartzCore -framework Metal -framework IOSurface \
  -framework CoreVideo -o "$OUT/probe-bin"
rm -rf "$OUT/probe.app"
cp -c -R "$ENGINE_BUILD/suitecut-browser.app" "$OUT/probe.app"
cp "$OUT/probe-bin" "$OUT/probe.app/Contents/MacOS/suitecut-browser"
codesign -f -s - "$OUT/probe.app/Contents/MacOS/suitecut-browser" 2>/dev/null
xcrun clang -O2 -arch arm64 -fobjc-arc -Wall "$here/host.m" \
  -framework Cocoa -framework QuartzCore -framework IOSurface -framework ScreenCaptureKit \
  -framework CoreMedia -framework CoreVideo -o "$OUT/host"
echo "built $OUT/probe.app and $OUT/host"
