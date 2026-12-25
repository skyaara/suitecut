# Benchmarks

- [`eba/`](eba/README.md): EBA, the benchmark for browsers an agent controls.
- [`soak.mjs`](soak.mjs): the leak soak, below.

## Leak soak

```bash
npm ci --prefix benchmarks
node benchmarks/soak.mjs --cycles 300
```

[`soak.mjs`](soak.mjs) runs suitecut alone against a page it serves from `127.0.0.1`, so
nothing depends on the network. One control CLI and one engine repeat the same cycle: load a
new document with its stylesheet, script, eight images and ten fetches, read both outlines,
take a screenshot, click, then open and close a page in the profile and one in an incognito
context. Every 10 cycles (`--every`) it records, for the CLI, the engine's browser process
and each kind of Chromium child process, the memory (proportional set size), open
descriptors and threads, and at the end the growth per cycle over the second half of the
run, after caches have filled. Work that repeats should level off; what keeps rising is a
leak. It also prints the CPU time per cycle and the median time of each step, which makes it
a steady before-and-after measure. It reads `/proc`, so it runs on
Linux, and takes the control CLI from `SUITECUT_CONTROL` (default
`.suitecut/native-client-bench/suitecut-native-control`) and the engine from `SUITECUT_BROWSER`
(default `.suitecut/native-build/suitecut-browser`). `--out FILE.json` keeps every sample.

Build the engine as in [docs/building.md](../docs/building.md) and the control CLI, which needs
no CEF headers:

```bash
cmake -S native/client -B .suitecut/native-client-bench -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
ninja -C .suitecut/native-client-bench -j2 suitecut-native-control
```
