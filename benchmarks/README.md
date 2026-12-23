# Benchmarks

suitecut against [agent-browser](https://github.com/vercel-labs/agent-browser),
[browser-use](https://github.com/browser-use/browser-use) and, optionally,
[browse](https://github.com/anomalyco/browse), on the same public pages and the same tasks,
with one command. Every script is here; nothing is measured anywhere else.

```bash
npm ci --prefix benchmarks
node benchmarks/run.mjs --rounds 3
```

It writes `benchmarks/results/results.json` (every run, every call), `results.md` (the
tables) and `summary.json` (the medians the website shows).

## What is measured

Each round starts every tool cold: a new browser and a new, empty profile. The order of the
tools rotates each round, so none always runs first. Every tool runs headless at 1280×720 and
a device scale factor of 1.

**Pages** ([`tasks.mjs`](tasks.mjs)): Hacker News, Wikipedia "Web browser", MDN HTML, BBC
News, GitHub `microsoft/playwright`, the Python `asyncio` docs and the React tutorial. For
each page the tool loads it (waiting for the
`load` event), waits 1.5 s, then takes 3 snapshots and 3 viewport screenshots. The tables
use the median call.

- **Launch**: from starting the tool to a page that answers.
- **Snapshot**: the text an agent reads to choose what to do. Tokens are characters / 4.
  - suitecut: `observe` with `interactive`, the outline `suitecut-native-control` gives agents
    to choose a control (one line of text per control, heading and landmark, with refs), as
    the JSON line it prints; the default `observe`, the same outline with the page's text, is
    measured too.
  - agent-browser: `snapshot -i`, which its documentation recommends to agents; the full
    `snapshot` is measured too.
  - browser-use: `get_browser_state_summary()` and `dom_state.llm_representation()`, the
    text it sends its model. By default it leaves out elements more than 1000 px outside the
    viewport, so it is not a whole-page snapshot.
  - browse: `snapshot`, the compact outline it gives agents by default. It keeps to `<main>`
    when the page has one and stops after 80 lines, so it is not a whole-page snapshot
    either; `snapshot --mode aria`, the whole ARIA tree, is measured too.
- **Screenshot**: a viewport PNG.

**Tasks** ([`tasks.mjs`](tasks.mjs)): eleven read-only flows. Six are one or two steps, such
as opening the comments of the top Hacker News story, searching Wikipedia and reaching the
article, or opening `package.json` from a GitHub file list. Five cross several pages:

- Wikipedia from Web browser through Google Chrome and Chromium to Blink
- MDN from HTML through the elements reference to `<a>`
- GitHub from microsoft/playwright through Issues to Labels
- the Python docs through the library reference to `re`
- the React tutorial through Thinking in React to Adding Interactivity

GitHub and react.dev change pages without loading a new document, as many apps do. A step
that loads another page waits for its URL (`until`) before the next snapshot. Before each step
the adapter reads a snapshot and picks the first element whose ARIA role and name match the
step, then clicks or fills it by the tool's own ref. Every tool gets 5 s per action
(`ACTION_MS` in [`adapters/common.mjs`](adapters/common.mjs)); a step whose action fails
waits 0.5 s (`RETRY_MS`), takes a new snapshot and tries once more, as an agent that saw a
page still loading would, and counts as a retry. A task
passes when the page URL reaches the goal within 20 s. Task time runs from navigation to the goal; task tokens add up every
snapshot read along the way.

**CPU and memory**: while a run goes, [`run.mjs`](run.mjs) samples every process it started
every 0.5 s with `ps`: the adapter, suitecut's control CLI, the browser and all its helper
processes, and agent-browser's daemon, which detaches from the command that starts it. CPU is
the sum of each process's CPU time; memory is the peak of their summed resident sizes, which counts
pages that processes share more than once, for every tool alike.

No LLM is involved: a model would add its own latency, cost and randomness, and the same
choices are made for every tool. What is measured is what the browser layer costs an agent.

## Fairness

- Every tool gets the same pages, tasks, viewport and timeouts, and only the role and name it
  shows in its own snapshot.
- Every element a task clicks is on the first screen, because browser-use lists only the
  elements near the viewport, and scrolling is not what the tasks measure.
- browser-use runs with its default extensions off, one of which hides cookie banners, so all
  tools load the same page.
- agent-browser times include starting its CLI for each command, as an agent calls it.
- suitecut runs `suitecut-native-control` in its persistent JSON-lines mode: one control
  process owns the engine for the whole run, and each call is one request line and one reply,
  as an agent holding its MCP connection works (MCP is the same loop with JSON-RPC framing).
  Its times do not include starting a process per command. Actions are sent with
  `response: "none"`, so `act` returns no observation of its own; the harness reads one
  snapshot before each step, as for every tool. The harness reads suitecut's URL from an
  observation scoped to `<head>` (a few milliseconds), because `get url` has no deadline and
  can stop answering after a key press that navigates. A suitecut navigation or snapshot gets
  30 s, the longest deadline the native tools accept; the other tools use their own defaults.
- browse ([anomalyco/browse](https://github.com/anomalyco/browse), the browser tool of
  OpenCode) is optional: `--tools suitecut,agent-browser,browser-use,browse`. It drives a
  Chromium through an extension, so its adapter starts a relay with its own data folders
  and a headless Chromium with a new profile and the unpacked extension, then pairs them
  as `browse install` does. Launch time includes that pairing, which a person does once.
  Each command starts the browse CLI, as for agent-browser. browse paces its input like a
  person by default; the adapter turns that off (`OPENCODE_BROWSER_HUMAN_INPUT=0`) because
  the other tools send input at once, and `BROWSE_HUMAN_INPUT=1` measures the default.
- On Linux, CPU time is read from `/proc`, because `ps` there rounds every process down to
  a whole second.
- Real sites change from minute to minute and network time varies. Compare tools within one
  run and look at `load1` (the machine's load average) in `results.json`.

## Leak soak

```bash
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
a steadier before-and-after measure than the public pages. It reads `/proc`, so it runs on
Linux, and takes the same `SUITECUT_CONTROL` and `SUITECUT_BROWSER` as the benchmark, with
the Linux build's `.suitecut/native-build/suitecut-browser` as the engine when
`SUITECUT_BROWSER` is not set; `--out FILE.json` keeps every sample.

## Running it

Build the suitecut engine as in [docs/building.md](../docs/building.md) and the native
control CLI, which needs no CEF headers. Copy the engine first if its build directory may be
rebuilt during a run:

```bash
ditto .suitecut/native-build/suitecut-browser.app \
  .suitecut/bench-engine/suitecut-browser.app
cmake -S native/client -B .suitecut/native-client-bench -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
ninja -C .suitecut/native-client-bench -j2 suitecut-native-control
```

Then install the others:

```bash
npm install -g agent-browser && agent-browser install
```

```bash
python3 -m venv .venv-bench && .venv-bench/bin/pip install 'browser-use==0.13.14'
```

browser-use 1.0 removed the event classes the adapter drives it with, so the adapter needs
a 0.13 release until it is ported.

browse needs its CLI, a Chromium that accepts `--load-extension` (Chromium or Chrome for
Testing; branded Chrome refuses it) and the extension built from its source:

```bash
npm install -g @opencode/browse
```

```bash
git clone --depth 1 --branch v0.1.5 https://github.com/anomalyco/browse .suitecut/browse-src
```

```bash
(cd .suitecut/browse-src && bun install --frozen-lockfile && bun run build)
```

Environment variables:

| Variable             | Default                                                                          |
| -------------------- | -------------------------------------------------------------------------------- |
| `SUITECUT_CONTROL`   | `.suitecut/native-client-bench/suitecut-native-control`                          |
| `SUITECUT_BROWSER`   | `.suitecut/bench-engine/suitecut-browser.app/Contents/MacOS/suitecut-browser`    |
| `AGENT_BROWSER`      | `agent-browser` on `PATH`                                                        |
| `BROWSER_USE_PYTHON` | `python3` (use the venv's `python`)                                              |
| `CHROME`             | `/Applications/Google Chrome.app/Contents/MacOS/Google Chrome` (for browser-use) |
| `BROWSE`             | `browse` on `PATH`                                                               |
| `BROWSE_CHROME`      | `CHROME`, else `/Applications/Chromium.app/Contents/MacOS/Chromium`              |
| `BROWSE_EXTENSION`   | `browse-extension` (use `.suitecut/browse-src/dist`)                             |
| `BROWSE_CHROME_ARGS` | none (extra Chromium switches, such as `--no-sandbox` in a container)            |
| `BROWSE_HUMAN_INPUT` | `0` (`1` keeps browse's human-like input)                                        |
| `BROWSE_SNAPSHOT`    | `{}` (snapshot options as JSON; see below)                                       |

browse's default snapshot leaves out controls outside `<main>` and past its 80 lines, and
tells the agent how to ask for more. The harness reads one snapshot per step, so with the
default a task whose target is not in that outline fails.
`BROWSE_SNAPSHOT='{"interactive":true,"within":"body","maxItems":200}'` reads the controls of
the whole page in one snapshot, as agent-browser's `snapshot -i` does; run both to see the
range.

On Linux the engine is the executable itself: `SUITECUT_BROWSER=.suitecut/native-build/suitecut-browser`.
The suitecut defaults are relative to the repository root. `--tools suitecut,agent-browser`
runs a subset of tools, `--sites news.ycombinator.com,github.com` a subset of pages (by host)
and `--tasks hn-open-comments,github-hops` a subset of tasks (by name; an empty value runs
none), and `--out` writes somewhere else. Point `--out` at a scratch directory for a trial
run so `results/` keeps the published numbers. The run stops if less than 2 GB of disk is
free.

## Files

- [`run.mjs`](run.mjs) runs every round and writes `results.json`.
- [`tasks.mjs`](tasks.mjs) lists the pages and tasks.
- [`soak.mjs`](soak.mjs) is the leak soak.
- [`schema.mjs`](schema.mjs) defines what adapters receive and print.
- [`adapters/`](adapters) has one adapter per tool. Each runs one cold session and prints
  one JSON line.
- [`report.mjs`](report.mjs) turns `results.json` into `results.md` and `summary.json`.
