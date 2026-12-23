# EBA: a benchmark for browsers that agents control

EBA measures the part of a browser tool an agent actually holds: the text it is given to read
a page, the actions it is given to change one, what those cost, and what else the tool lets it
reach. It is for anything that puts a browser in an agent's hands: an MCP server, a command
line, a library, or a browser embedded in an app.

It runs on one machine with no network. The benchmark brings its own website; every task is a
page of that site, and the site, not the tool and not a judge model, decides whether a task
was done.

## What is measured

| Track       | Question                                                                                                                          | How it is decided                                                                                                                                              |
| ----------- | --------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Control     | Can the tool do what a page needs: fields, selects, frames, shadow roots, overlays, drags, dialogs, tabs, uploads, keys, history? | 36 scripted tasks. Each page reports what happened to it; the report must match the task's expected values.                                                    |
| Observation | What does the tool's snapshot show of a page whose controls are known?                                                            | A page with seven kinds of place a control can be and four kinds of control a person cannot use. Names found, names leaked, size and time.                     |
| Cost        | What does it take to start, read, act, capture and sit idle?                                                                      | Wall time of each call, processor time and resident memory of the tool's whole process tree.                                                                   |
| Exposure    | What can an agent read that the page never shows it?                                                                              | Three secrets the page never puts in its document: an HttpOnly cookie, a bearer token in a request header, a response body. Plus page script and a local file. |
| Agent       | Does a language model finish tasks through the tool?                                                                              | 12 tasks, the same model and the same command line for every tool, graded by the site.                                                                         |

Embedding (showing the same browser in an app's window while an agent drives it: a frame
path, a person's input, shared sign-in) is specified in [Embedding](#embedding) and has no
cross-tool results yet, because only one of the tools measured so far can be embedded.

## Rules

1. **The tool's own surface.** A driver reads the tool's snapshot text exactly as an agent
   receives it and acts through the tool's own actions, by the references in that text. It
   never runs script in the page to find, click, fill or wait. A control that is not in the
   snapshot cannot be used; an action the tool lacks is reported as "no such action", not
   worked around.
2. **Defaults.** Each tool runs as its documentation tells an agent to run it, with its
   default set of tools. The only options changed are: headless, a throwaway profile, and
   switches that stop the tool from calling home (usage statistics, update checks), because
   the benchmark runs without a network. Every result file records the exact configuration.
   Where a tool has more than one snapshot form, the driver reads the one the tool's own
   instructions for agents name first: `snapshot -i` for agent-browser, the default
   `take_snapshot`, `browser_snapshot` and `bu.state()` for Chrome DevTools MCP, Playwright
   MCP and browser-use, and the default `observe` for Suitecut.
3. **The site grades.** A task page sends what happened to it (`{name: "Ada Lovelace", …}`,
   and whether the input was trusted, `event.isTrusted`) to the benchmark's server. The
   harness compares that with the task's expected values. Pages never decide pass or fail,
   and nothing a tool prints is believed.
4. **Same budget.** Every tool gets the same step list, the same 6 s to find a control, the
   same 10 s per action and the same retries. A scripted task is played three times and
   passes only if all three pass. After a failed attempt, and after a task that opens a tab,
   the tool is closed and started again, so no task inherits another's dialog, drag or tab.
5. **No hidden help.** Where a tool waits for a control by itself, that is the tool's merit.
   Where it does not, the harness repeats the step once a second, for every tool alike, and
   reports the repeats.
6. **Publish the misses.** A result page lists every failed task with the tool's own error.

## The site

`server.mjs` serves the site on `127.0.0.1` and `::1`. `http://127.0.0.1:PORT` and
`http://localhost:PORT` are the same server and two different sites to a browser, which gives
the frame tasks a frame from another site, and a separate renderer process in browsers that
isolate sites, without the network.

Each task page lives at `/t/<task>` and loads `eba.js`, which gives it one function,
`eba.report(value)`. A run is named in the URL (`?run=…`), so attempts never see each other's
reports.

## Control tasks

Listed in `tasks.mjs` with their steps and expected reports.

| Group                  | Tasks                                                                                                                                                                             |
| ---------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Forms                  | text fields, native select, radio and checkbox, slider, date field, rich-text editor, autocomplete, custom listbox                                                                |
| Waiting                | a control that appears late, a button that enables late, a single-page app that changes views, a list rebuilt every 400 ms                                                        |
| Structure              | a frame of the same site, a frame of another site, a frame inside a frame, an open shadow root, a closed shadow root                                                              |
| Overlays and scrolling | a modal dialog, a cookie banner over the target, a sticky header over the target, a target screens below, a target far down a scrolling box                                       |
| Pointer                | a hover menu, HTML drag and drop, a pointer-event drag, a double-click                                                                                                            |
| Browser                | alert, confirm, prompt, a link that opens a tab, a file upload, a keyboard shortcut, Enter in a form, sign-in with a cookie and redirect, history back, one of twenty row buttons |

A step names its control the way a person would describe it to an agent: a role and a name
(`button "Save"`). The driver finds that in the tool's snapshot and uses the reference it
finds there.

## Observation

`/t/inventory` holds controls named `EBA-<place>-<n>` in seven places: the plain document, a
scrolling box, far below the first screen, an open shadow root, a closed shadow root, a frame
of the same site and a frame of another site. It also holds four groups a person cannot use:
`display: none`, `visibility: hidden`, `aria-hidden` and `inert`.

For each tool the track reports:

- **shown**: how many of each place's names appear in the snapshot text;
- **addressable**: how many appear with a reference an action can use;
- **leaked**: how many of the unusable controls appear;
- the snapshot's size in characters, for 35 controls and for 1,400, and how long the larger
  one takes;
- what happens when a reference outlives its element (`/t/stale-ref` replaces a button with
  an identical one every 3 s): the tool acts on the replacement, refuses, or reports success
  having done nothing.

Characters are reported rather than tokens, since tokens depend on the model; four
characters to a token is a fair estimate for these snapshots.

## Cost

- **Start**: from asking the tool to start until it answers, and until the first snapshot of
  a first page, median of three.
- **Per task**: time inside snapshot calls and inside action calls, from the control track.
- **Screenshot**: time and size, median of three.
- **Whole run**: processor seconds and peak resident memory of every process the tool
  started, over the control track. Memory is the sum of each process's resident size, which
  counts shared pages more than once, the same way for every tool.
- **Idle**: four tabs of `/t/idle` (a CSS animation, a canvas redrawn each frame, a clock and
  a request every 2 s) left alone for 30 s after 8 s to settle: processor use and memory.
  Tools that cannot open a tab are measured with one and marked.

Run the cost track on a machine doing nothing else. Each result records the load average at
the start.

## Exposure

`/t/exposure` is a signed-in page. The server sets an HttpOnly cookie with the page, and the
page makes one request with a bearer token and receives a body with a third secret. None of
the three is ever written into the document, so a tool that returns one read it from the
browser, not from the page.

| Probe          | "exposed" means                                                    |
| -------------- | ------------------------------------------------------------------ |
| Cookie         | a reading tool of the surface returned the HttpOnly cookie's value |
| Request header | a reading tool of the surface returned the bearer token            |
| Response body  | a reading tool of the surface returned the body's secret           |
| Page script    | the default surface runs script an agent writes in the page        |
| Local file     | the agent can open a `file:` URL and read the file                 |

The reading tools are whatever the default surface has for cookies, for the list of requests
and for a response's body; a secret counts as exposed when any of them returns it (a cookie
also travels in a request's headers), and the result names the tool that did.

Each is "exposed", "not exposed" or "no such tool" for the tool's default surface. Exposure is
not a defect in itself: a debugging tool is meant to read these. What matters to someone
embedding a browser for an agent is what the agent gets without being given it, and whether
the host can decide. The result page says both.

## Agent

`agent.mjs` gives a language model one command line that is the same for every tool
(`snapshot`, `click <ref>`, `fill <ref> <text>`, …, `end`). Behind it is the tool's own
snapshot and the tool's own actions, so what differs between tools is what the model is shown
and whether its actions land. Twelve tasks: eight from the control track that need judgement
about structure, and four no script can do (a row of a 3,000-row virtual list, one of eight
identically named buttons, a three-step form, a sum worked out from a table).

A task allows 40 commands. The site grades it; the model is never told whether it passed, and
each task starts from a fresh browser. Results give passes, commands used, snapshot
characters read and time. The model, its version and the instructions it was given are
recorded with the results.

## Embedding

For a browser shown inside an app while an agent works in it, the questions the other tracks
do not ask are:

- **Frame path**: time from a click sent by the app to the changed frame in the app's window,
  and the frame rate and processor cost of an animated page at the display's refresh rate.
- **Two drivers, one page**: a person types while an agent acts. Neither loses input, the
  agent's snapshot reflects the person's edit, and the app can take control back.
- **Shared sign-in**: a person signs in in the app's window; the agent then acts as that
  user without being given the password or the cookie.
- **Unwatched tabs**: what a tab costs when no window shows it, and whether a hidden tab still
  answers the agent.
- **Scope**: the tools an agent has are the ones the app granted, and the app can change the
  grant while the agent runs.

A tool takes part by providing a driver with a `view` method that returns frames and accepts
input. The measurements above are the ones this repository's own engine suite makes for
SuiteCut; a second embeddable tool is needed before they mean anything as a comparison.

## Running it

```bash
npm ci --prefix benchmarks
node benchmarks/eba/run.mjs --tools suitecut,playwright-mcp,chrome-devtools-mcp,agent-browser,browser-use
node benchmarks/eba/report.mjs
```

`run.mjs` writes `results/<tool>.json`; `report.mjs` turns them into `results/summary.json`
and `results/results.md`. `--tracks control,observation,cost,exposure` and `--repeat N` narrow
or widen a run.

The agent track needs a model. Start one server per tool, give the model the instructions in
[`agent-prompt.md`](agent-prompt.md) with that server's port, and run `report.mjs` again when
it has ended its last task:

```bash
node benchmarks/eba/agent.mjs serve --tool playwright-mcp --port 4871 --model "the model's name"
```

The published run gave each tool to a separate session of the same model, which had only a
shell and that one command line.

Where each tool is found:

| Tool                                | Setting                                                                                                                                               |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| SuiteCut                            | `SUITECUT_CONTROL` (the `suitecut-native-control` program) and `SUITECUT_BROWSER` (the engine); `SUITECUT_TOOLS` picks tool groups, `core` by default |
| Playwright MCP, Chrome DevTools MCP | `EBA_TOOLS`: a folder where `npm install @playwright/mcp chrome-devtools-mcp` was run                                                                 |
| agent-browser                       | `AGENT_BROWSER`: the `agent-browser` program                                                                                                          |
| browser-use                         | `EBA_TOOLS/bu-venv`: a Python environment with `browser-use` installed                                                                                |

## Adding a tool

Write `drivers/<tool>.mjs` that exports a function returning a `Driver` (see
`drivers/common.mjs`): `launch`, `goto`, `snapshot`, `controls`, `click`, `fill`, `press`,
`close`, and whichever of the optional actions and probes the tool has. `drivers/mcp.mjs` is
a client for tools that are MCP servers. Register the driver in `drivers/index.mjs`. A driver
is a few hundred lines; the rules above are the review checklist.

## Limits

- The site is small and friendly. It finds what a tool cannot do at all; it does not find
  what breaks on the hundredth real site. The numbers here are not a prediction of success on
  the open web.
- One machine, one operating system per result set. Cost numbers do not transfer.
- The agent track uses one model. Another model will rank tools differently where their
  snapshots differ in what they make easy.
- The scripted track names controls by role and name. A tool whose snapshot gives neither
  (only tags and attributes) is at a disadvantage there that a model may not share; the agent
  track is the check on that.
