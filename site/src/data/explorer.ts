// The codebase explorer: every part of Suitecut placed on one map, what each
// does in plain words, where it lives, what it talks to and how you use it.
//
// Coordinates are in map units (CSS pixels at 100% zoom). Paths are relative to
// the repository root; the page counts and lists their files at build time.

import { snippets } from './components.js'

export type Group = 'you' | 'sdk' | 'session' | 'shared' | 'engine' | 'outside' | 'tooling'

export interface Part {
  readonly id: string
  readonly group: Group
  readonly name: string
  /** A short second line on the map. */
  readonly kind: string
  readonly x: number
  readonly y: number
  readonly w?: number
  readonly h?: number
  /** What it does, for anyone. */
  readonly plain: string
  /** How it does it, for engineers. */
  readonly tech?: string
  /** Files and folders, relative to the repository root. */
  readonly paths?: readonly string[]
  /** A page on this site that goes deeper. */
  readonly doc?: { readonly label: string; readonly href: string }
}

export interface Example {
  readonly lang: 'c' | 'cpp' | 'json' | 'bash' | 'cmake'
  readonly code: string
}

export interface Link {
  readonly from: string
  readonly to: string
  readonly label?: string
  readonly both?: boolean
  readonly dashed?: boolean
  /**
   * How the wire runs: sideways (`h`), along a horizontal lane at this y, or
   * around the right of both boxes at this x. Default: by their positions.
   */
  readonly route?: 'h' | { readonly lane: number } | { readonly side: number }
  /** Drawn only while this way of using Suitecut is shown. */
  readonly view?: string
}

export interface Region {
  readonly id: string
  readonly group: Group
  readonly name: string
  readonly path?: string
  /** Shown closed, as a black box, until someone opens it. */
  readonly box?: { readonly line: string }
  readonly x: number
  readonly y: number
  readonly w: number
  readonly h: number
}

export const groups: Record<Group, string> = {
  you: 'Your side',
  sdk: 'SDK',
  session: 'Session',
  shared: 'Shared',
  engine: 'Engine',
  outside: 'Outside the repo',
  tooling: 'Tests and tooling',
}

export const world = { width: 2900, height: 1340 }

export const regions: readonly Region[] = [
  { id: 'you', group: 'you', name: 'Your side', x: 40, y: 60, w: 320, h: 720 },
  {
    id: 'sdk',
    group: 'sdk',
    name: 'SDK',
    path: 'native/client',
    box: { line: 'The library your code links. It talks to a browser for you.' },
    x: 420,
    y: 40,
    w: 880,
    h: 920,
  },
  {
    id: 'session',
    group: 'session',
    name: 'Session',
    path: 'native/client/session',
    box: { line: 'Lets an app, an agent and the CLI share tabs.' },
    x: 1320,
    y: 40,
    w: 320,
    h: 260,
  },
  {
    id: 'shared',
    group: 'shared',
    name: 'Shared',
    path: 'native/shared',
    box: { line: 'One way to read a page, in every browser.' },
    x: 1320,
    y: 330,
    w: 320,
    h: 260,
  },
  {
    id: 'engine',
    group: 'engine',
    name: 'Engine',
    path: 'native/browser',
    box: { line: 'Real Chromium in its own process, and everything a page needs.' },
    x: 1700,
    y: 40,
    w: 1140,
    h: 760,
  },
  {
    id: 'outside-engine',
    group: 'outside',
    name: 'Outside the repo',
    x: 1990,
    y: 830,
    w: 850,
    h: 170,
  },
  {
    id: 'outside-sdk',
    group: 'outside',
    name: 'Outside the repo',
    x: 420,
    y: 1000,
    w: 880,
    h: 200,
  },
  {
    id: 'tooling',
    group: 'tooling',
    name: 'Tests and tooling',
    path: 'tests, model-checking, benchmarks, scripts, docs',
    box: { line: 'Tests, benchmarks, build scripts and docs.' },
    x: 1320,
    y: 1060,
    w: 1520,
    h: 240,
  },
]

const tile = { w: 190, h: 82 }
const tiles = (
  start: { x: number; y: number },
  items: readonly Omit<Part, 'x' | 'y' | 'group' | 'w' | 'h'>[],
): Part[] =>
  items.map((item, index) => ({
    ...item,
    group: 'engine',
    x: start.x + Math.floor(index / 6) * 205,
    y: start.y + (index % 6) * 104,
    ...tile,
  }))

const docs = {
  embedding: { label: 'Embedding guide', href: '/docs/embedding' },
  agents: { label: 'Agents and MCP', href: '/docs/agents' },
  recording: { label: 'Recording and streaming', href: '/docs/recording' },
  how: { label: 'How it works', href: '/docs/how-it-works' },
  start: { label: 'Getting started', href: '/docs' },
  benchmarks: { label: 'Benchmarks', href: '/benchmarks' },
}

const sdk = 'native/client'
const head = `${sdk}/include/suitecut`

export const parts: readonly Part[] = [
  // Your side
  {
    id: 'you-app',
    group: 'you',
    name: 'Your app',
    kind: 'a Mac app with a tab in it',
    x: 70,
    y: 110,
    plain:
      'A Mac app that wants a real browser tab inside its own window. It draws the page and passes on the person’s clicks and typing.',
    doc: docs.embedding,
  },
  {
    id: 'you-code',
    group: 'you',
    name: 'Your program',
    kind: 'C++ or C',
    x: 70,
    y: 340,
    plain:
      'Any program, a server, a test runner or a tool, that wants to open pages, read them, click and type, take screenshots or record video.',
    doc: docs.start,
  },
  {
    id: 'you-agent',
    group: 'you',
    name: 'Your AI agent',
    kind: 'any MCP client',
    x: 70,
    y: 640,
    plain:
      'A model with tools, such as Claude in an MCP client. It reads the page as text, acts on a control by its short ref or its name, and never needs a screenshot to find a button.',
    doc: docs.agents,
  },

  // SDK
  {
    id: 'sdk-embed',
    group: 'sdk',
    name: 'Embed API',
    kind: 'suitecut/embed.h',
    x: 460,
    y: 110,
    plain:
      'The calls a Mac app makes to show a browser tab in its own window: find the runtime, open a session, open tabs, attach a view, read frames and pass on input. Menus, find in page and zoom are in it too, so the tab can feel like part of the app.',
    tech: 'A C ABI (SC_EMBED_ABI_VERSION 1). Speaks protocol 1 of suitecut-session over a private Unix socket and never runs an engine in the app’s process. Frames arrive as IOSurfaces in NV12. Structs that grew are still taken at the size of the first release, so an older app can load a newer library.',
    paths: [`${head}/embed.h`, `${sdk}/src/embed`],
    doc: docs.embedding,
  },
  {
    id: 'sdk-c',
    group: 'sdk',
    name: 'C ABI',
    kind: 'suitecut/client.h',
    x: 460,
    y: 250,
    plain:
      'A plain C interface to the whole SDK, so any language that can call C, such as Swift, Rust, Go or Python, can use Suitecut.',
    tech: 'ABI-v1 opaque handles. Every call returns sc_status and fills sc_error; every options struct starts with struct_size and abi_version.',
    paths: [`${head}/client.h`, `${sdk}/src/c_api`],
    doc: docs.start,
  },
  {
    id: 'sdk-cpp',
    group: 'sdk',
    name: 'C++ API',
    kind: 'suitecut/browser.hpp',
    x: 460,
    y: 390,
    plain:
      'The friendly way to drive pages from C++: launch a browser, open pages, navigate, fill, click, read what is on screen and record it.',
    tech: 'C++20. Browser, context and page wrappers are move-only owners; the shared Transport is thread-safe. Observations and visual helpers sit beside it.',
    paths: [
      `${head}/browser.hpp`,
      `${head}/observation.hpp`,
      `${head}/visual.hpp`,
      `${sdk}/src/browser`,
    ],
    doc: docs.start,
  },
  {
    id: 'sdk-cli',
    group: 'sdk',
    name: 'CLI and MCP server',
    kind: 'suitecut-native-control',
    x: 460,
    y: 670,
    plain:
      'The same library as a terminal command with named sessions, and as an MCP server that an AI agent connects to.',
    tech: 'MCP over stdio. Tool groups: core, network, state, debug, media, devtools and all, or one code tool in code mode; the CLI enforces the chosen catalogue on every call. An MCP client and a named session keep their files in one directory, the files root.',
    paths: [
      `${sdk}/examples/control_cli.cpp`,
      `${sdk}/examples/control_cli.hpp`,
      `${sdk}/examples/control.cpp`,
      `${sdk}/skills`,
    ],
    doc: docs.agents,
  },
  {
    id: 'sdk-agent',
    group: 'sdk',
    name: 'Agent tools',
    kind: 'observe, act, wait',
    x: 460,
    y: 530,
    plain:
      'Ready-made tools for an AI agent: look at the page, act on an element, wait for something to happen. They also read tables and lists as rows, and keep the files an agent names in one folder. No model is built in; your agent brings its own.',
    tech: 'SimpleAgent’s three synchronous tools over AgentDriver. A ref names one element for as long as it is in the page, and a control’s role and name work wherever a ref does. FilesRoot checks every file path an agent names; the raw protocol tools are outside it. Code mode lets an agent run a short script of tool calls in one go.',
    paths: [
      `${head}/agent.hpp`,
      `${head}/agent_driver.hpp`,
      `${head}/agent_tools.hpp`,
      `${head}/simple_agent.hpp`,
      `${head}/code_mode.hpp`,
      `${sdk}/src/agent`,
    ],
    doc: docs.agents,
  },
  {
    id: 'sdk-core',
    group: 'sdk',
    name: 'Core',
    kind: 'JSON, images, logins',
    x: 740,
    y: 510,
    plain:
      'Small building blocks everything else uses: JSON, PNG decoding, and an encrypted store for saved logins.',
    tech: 'Exact-integer JSON with strict parsing; an authenticated, encrypted credential store keyed by a caller-supplied master password, with private file modes.',
    paths: [`${head}/json.hpp`, `${head}/image.hpp`, `${head}/credentials.hpp`, `${sdk}/src/core`],
  },
  {
    id: 'sdk-transport',
    group: 'sdk',
    name: 'Transport',
    kind: 'picks the browser',
    x: 740,
    y: 320,
    plain:
      'Picks which browser to talk to, the Suitecut engine, Chrome or Firefox, and carries each request there and back with a deadline.',
    tech: 'Decodes the engine’s binary packets, selects the backend and owns request lifetimes, caller-set event limits and process teardown.',
    paths: [`${head}/transport.hpp`, `${sdk}/src/transport`],
    doc: docs.how,
  },
  {
    id: 'sdk-chromium',
    group: 'sdk',
    name: 'Chrome backend',
    kind: 'DevTools protocol',
    x: 1020,
    y: 200,
    plain:
      'Lets the same code drive an installed Chrome or Chromium instead of the Suitecut engine.',
    tech: 'Chrome DevTools Protocol browser state and commands, over a private pipe rather than a debugging port.',
    paths: [`${sdk}/src/backends/chromium`],
  },
  {
    id: 'sdk-wire',
    group: 'sdk',
    name: 'Wire',
    kind: 'pipes, sockets, TLS',
    x: 1020,
    y: 680,
    plain:
      'The connections themselves: pipes to a browser process, or WebSockets to a remote one, with TLS.',
    tech: 'Pipe and WebSocket transport, TLS through OpenSSL with trust and hostname checks, and process lifetime. Shared by both backends.',
    paths: [`${sdk}/src/wire`],
  },
  {
    id: 'sdk-firefox',
    group: 'sdk',
    name: 'Firefox backend',
    kind: 'WebDriver BiDi',
    x: 1020,
    y: 440,
    plain: 'Lets the same code drive Firefox.',
    tech: 'WebDriver BiDi browser state and commands over the shared wire.',
    paths: [`${sdk}/src/backends/firefox`],
  },
  {
    id: 'sdk-examples',
    group: 'sdk',
    name: 'Examples',
    kind: 'programs to copy',
    x: 460,
    y: 810,
    plain:
      'Small working programs: an agent, a recorder, reading a window, plain C, driving Chrome, and a Mac app that embeds a tab.',
    paths: [
      `${sdk}/examples/agent.cpp`,
      `${sdk}/examples/chromium.cpp`,
      `${sdk}/examples/raw.c`,
      `${sdk}/examples/read_window.cpp`,
      `${sdk}/examples/record.cpp`,
      `${sdk}/examples/embed-macos`,
    ],
    doc: { label: 'Examples', href: '/examples' },
  },
  {
    id: 'sdk-build',
    group: 'sdk',
    name: 'Build and install',
    kind: 'CMake package',
    x: 740,
    y: 670,
    plain:
      'How the SDK is built and installed, so your project adds it with two lines of CMake. It builds without CEF, Node or a browser download.',
    tech: 'find_package(SuiteCutClient) and the SuiteCut::Client target, backed by one libsuitecut_client. Each module is an explicit CMake object target.',
    paths: [
      `${sdk}/CMakeLists.txt`,
      `${sdk}/CMakePresets.json`,
      `${sdk}/cmake`,
      `${sdk}/src/CMakeLists.txt`,
      `${sdk}/examples/CMakeLists.txt`,
    ],
    doc: docs.start,
  },

  // Session
  {
    id: 'session',
    group: 'session',
    name: 'Session service',
    kind: 'suitecut-session',
    x: 1350,
    y: 120,
    w: 260,
    h: 96,
    plain:
      'A small background program that owns the engine and lets several clients share its tabs: your app’s window, an agent and the command line, each knowing who is in control. The app decides which tools the agent gets.',
    tech: 'Protocols 0 and 1 over a private Unix socket. Starts the engine, keeps each owner’s tabs, and tracks control of every tab (unclaimed, agent or person) with a generation that grows on each hand-over. A host grants an agent its tool groups, and an agent’s files stay in the session’s files root.',
    paths: [`${sdk}/session`],
    doc: docs.embedding,
  },

  // Shared
  {
    id: 'shared',
    group: 'shared',
    name: 'DOM and ARIA helpers',
    kind: 'one view of every page',
    x: 1350,
    y: 410,
    w: 260,
    h: 96,
    plain:
      'Scripts that read a page’s structure and accessibility tree. The engine and both backends share them, so an agent sees a page the same way in every browser.',
    tech: 'Protocol-independent, CEF-free DOM queries, semantic snapshots and ARIA formatting, in plain C++ headers.',
    paths: ['native/shared'],
  },

  // Engine: the compiled modules
  {
    id: 'engine-protocol',
    group: 'engine',
    name: 'Protocol',
    kind: 'commands in, packets out',
    x: 1740,
    y: 110,
    plain:
      'How the engine talks to the world: it reads commands and writes back results, frames and sound.',
    tech: 'Newline-delimited JSON commands on stdin, length-prefixed binary packets on stdout. Packet values, output queues, reply credits, a writer thread and publication receipts.',
    paths: ['native/browser/protocol'],
    doc: docs.how,
  },
  {
    id: 'engine-runtime',
    group: 'engine',
    name: 'Runtime',
    kind: 'the control room',
    x: 1740,
    y: 250,
    plain:
      'The engine’s control room: it starts up, owns every private browsing context and page, sends each command to the right place, and shuts down cleanly.',
    tech: 'Engine ownership, contexts, startup, command routing, deadlines, accepted work and physical shutdown. The engine waits for an empty page registry before it quits.',
    paths: ['native/browser/runtime'],
  },
  {
    id: 'engine-page',
    group: 'engine',
    name: 'Page',
    kind: 'one open tab',
    x: 1740,
    y: 400,
    plain:
      'One open tab. It wraps Chromium’s browser object and carries out what is asked of a page: navigate, click, read, capture. It also keeps track of iframes as they move between Chromium’s processes.',
    tech: 'The CEF page adapter (Source), its callbacks and page-scoped commands: lifecycle, capture, navigation, DevTools, frames, input, DOM and network. frame_ownership.h decides which DevTools session speaks for an iframe that changes its process; model checking tries the orders of its events.',
    paths: ['native/browser/page'],
  },
  {
    id: 'engine-process',
    group: 'engine',
    name: 'Process',
    kind: 'browser, renderer, GPU',
    x: 1740,
    y: 550,
    plain:
      'Sets up Chromium’s separate processes, for the browser, each page and the GPU, and the order they shut down in.',
    tech: 'CEF application configuration, platform-neutral process dispatch and the shutdown sequence.',
    paths: ['native/browser/process'],
  },
  {
    id: 'engine-app',
    group: 'engine',
    name: 'App shell',
    kind: 'macOS, Linux untested',
    x: 1740,
    y: 690,
    plain:
      'Where the engine meets the operating system: its Mac and Linux entry points, windows, profiles and menus. The Linux entry point is not tested for 0.1.2.',
    tech: 'Platform entry points (main_mac.mm, main_linux.cc), helpers, the renderer app, profiles and window glue.',
    paths: ['native/browser/app', 'native/browser/resources', 'native/browser/entitlements'],
  },
  // Engine: the controller domains
  ...tiles({ x: 2020, y: 110 }, [
    {
      id: 'engine-dom',
      name: 'DOM',
      kind: 'elements and ARIA',
      plain: 'Finds elements and reads the page’s structure and accessibility tree.',
      tech: 'Queries, element state, ARIA and accessibility trees, frames and handles.',
      paths: ['native/browser/dom'],
    },
    {
      id: 'engine-input',
      name: 'Input',
      kind: 'keys, mouse, touch',
      plain: 'Types, clicks, scrolls and drags the way a person does, and answers dialogs.',
      tech: 'Keyboard, mouse, touch, drag, forms and dialogs.',
      paths: ['native/browser/input'],
    },
    {
      id: 'engine-network',
      name: 'Network',
      kind: 'routes and requests',
      plain: 'Watches, blocks or changes any request a page makes, and says how each one ended.',
      tech: 'Request interception, routes, bodies, logins, WebSocket routing and URL predicates. network_controls.h puts one request’s reports from several processes together; model checking tries their orders.',
      paths: ['native/browser/network'],
    },
    {
      id: 'engine-context',
      name: 'Contexts',
      kind: 'private sessions',
      plain:
        'Separate, private browsing sessions inside one engine, each with its own cookies, permissions and settings.',
      tech: 'Browser contexts: settings, permissions, bindings, routes and video options.',
      paths: ['native/browser/context'],
    },
    {
      id: 'engine-snapshots',
      name: 'Snapshots',
      kind: 'stable element names',
      plain: 'Gives each element a short, stable name that an agent can point at.',
      tech: 'Snapshot references and their stable refs.',
      paths: ['native/browser/snapshots'],
    },
    {
      id: 'engine-media',
      name: 'Recording',
      kind: 'video, sound, streams',
      plain: 'Turns painted frames and the page’s sound into video files and live streams.',
      tech: 'Capture, the recording and streaming pipelines, encoders (FFmpeg, and VideoToolbox H.264 on macOS) and audio, on one clock.',
      paths: ['native/browser/media'],
      doc: docs.recording,
    },
    {
      id: 'engine-locators',
      name: 'Locators',
      kind: 'find and wait',
      plain: 'Finds elements by text, role or selector, and waits for them to appear.',
      tech: 'Locator handlers, normalization, highlighting and selector waits.',
      paths: ['native/browser/locators'],
    },
    {
      id: 'engine-lifecycle',
      name: 'Lifecycle',
      kind: 'idle, leaving, time',
      plain: 'Knows when a page is idle, about to leave, or paused in time.',
      tech: 'Virtual time, page activation, before-unload and idle detection.',
      paths: ['native/browser/lifecycle'],
    },
    {
      id: 'engine-debugger',
      name: 'Debugger',
      kind: 'breakpoints',
      plain: 'Breakpoints, stepping and running JavaScript inside the page.',
      tech: 'Breakpoints, call frames, scopes, scripts and evaluation.',
      paths: ['native/browser/debugger'],
    },
    {
      id: 'engine-trace',
      name: 'Tracing',
      kind: 'what happened',
      plain: 'Records what happened on a page so it can be looked at later.',
      tech: 'Journals, archives, DOM trees, live and raw traces.',
      paths: ['native/browser/trace'],
    },
    {
      id: 'engine-har',
      name: 'HAR',
      kind: 'network archives',
      plain: 'Saves a page’s network traffic and plays it back.',
      tech: 'HAR recording, replay and network archives.',
      paths: ['native/browser/har'],
    },
    {
      id: 'engine-http',
      name: 'HTTP client',
      kind: 'outside any page',
      plain: 'The engine’s own web requests, made outside any page.',
      tech: 'A curl transport, cookies and request policy.',
      paths: ['native/browser/http'],
    },
    {
      id: 'engine-init',
      name: 'Init scripts',
      kind: 'before the page',
      plain: 'Scripts that run in every page before the page’s own code. The page can’t read them.',
      tech: 'Init scripts and the startup snapshot sent to renderers. The snapshot is given only for a random key of its context, which page script never sees, so a page can’t read the scripts.',
      paths: ['native/browser/init'],
    },
    {
      id: 'engine-storage',
      name: 'Storage',
      kind: 'cookies, local storage',
      plain: 'Saves and restores cookies and local storage, so a login can be reused.',
      tech: 'Storage state codecs and scripts.',
      paths: ['native/browser/storage'],
    },
    {
      id: 'engine-credentials',
      name: 'Credentials',
      kind: 'saved logins',
      plain: 'Keeps logins encrypted and fills them into login pages.',
      tech: 'The credential store, its encryption and login pages.',
      paths: ['native/browser/credentials'],
    },
    {
      id: 'engine-artifacts',
      name: 'Artifacts',
      kind: 'screenshots, downloads',
      plain:
        'Screenshots, screenshot comparisons and downloads. An agent’s downloads stay in its own folder.',
      tech: 'Screenshots, screenshot assertions, artifacts and downloads. An agent’s download is checked against its files root again where it is written.',
      paths: ['native/browser/artifacts'],
    },
    {
      id: 'engine-coverage',
      name: 'Coverage',
      kind: 'code a page used',
      plain: 'Which of a page’s JavaScript and CSS actually ran.',
      tech: 'JavaScript and CSS coverage.',
      paths: ['native/browser/coverage'],
    },
    {
      id: 'engine-observability',
      name: 'Observability',
      kind: 'console and errors',
      plain: 'Console messages, page errors and memory use.',
      tech: 'Console journals, page errors and memory diagnostics.',
      paths: ['native/browser/observability'],
    },
    {
      id: 'engine-work',
      name: 'Work',
      kind: 'queues and shutdown',
      plain:
        'Queues and schedules the engine’s work, so nothing is lost when it shuts down. It also knows why an action failed and which requests it started.',
      tech: 'Accepted work, dispatch queues, budgets, reply credits and shutdown fences. action_outcome.h says why an action failed and whether the page got any input; action_requests.h, which requests it started.',
      paths: ['native/browser/work'],
    },
    {
      id: 'engine-workers',
      name: 'Workers',
      kind: 'web and service',
      plain: 'Web workers and service workers, and their network routes.',
      tech: 'Worker control and worker route fetches.',
      paths: ['native/browser/workers'],
    },
    {
      id: 'engine-controllers',
      name: 'Controllers',
      kind: 'adapters to the page',
      plain: 'The adapters that connect these features to the page and the engine.',
      tech: 'Private .inc fragments, grouped by domain, that adapt each feature into its owner’s state; focused tests use the same fragments.',
      paths: ['native/browser/controllers'],
    },
    {
      id: 'engine-patches',
      name: 'CEF patches',
      kind: 'sealed, not applied',
      plain:
        'Proposed changes to CEF itself, kept sealed with their hashes and not applied, until one is needed and re-tested.',
      paths: ['native/browser/cef-patches'],
    },
    {
      id: 'engine-tests',
      name: 'Engine tests',
      kind: 'control and fuzz',
      plain: 'Engine-wide checks: control, fuzzing and the rules that keep the layout clean.',
      tech: 'Control and fuzz tests, architecture checks and test support; each controller also has its own name_test.cc.',
      paths: ['native/browser/tests', 'native/browser/tools'],
    },
  ]),

  // Outside the repository
  {
    id: 'cef',
    group: 'outside',
    name: 'CEF and Chromium',
    kind: 'CEF 156.0.30',
    x: 2020,
    y: 885,
    w: 380,
    h: 100,
    plain:
      'The Chromium Embedded Framework: real Chromium, the same engine as Chrome, made to be built into other programs. Suitecut pins it and builds the engine on it.',
    tech: 'Pinned in native/browser/cef-build.json. The 0.1.2 archives shipped the official build; the macOS pin and the kit packager now default to a third-party codec build with H.264, AAC and HEVC.',
    paths: [
      'native/browser/cef-build.json',
      'native/browser/cef-codecs.json',
      'native/browser/CODECS.md',
    ],
    doc: { label: 'About', href: '/about' },
  },
  {
    id: 'out-media',
    group: 'outside',
    name: 'Videos and streams',
    kind: 'MP4, WebM, RTMP',
    x: 2440,
    y: 885,
    w: 380,
    h: 100,
    plain: 'Video files with sound, and live streams to services that take RTMP.',
    doc: docs.recording,
  },
  {
    id: 'out-chrome',
    group: 'outside',
    name: 'Installed Chrome',
    kind: 'or Chromium',
    x: 740,
    y: 1070,
    plain: 'A Chrome or Chromium already on the machine, for when you don’t need the engine.',
  },
  {
    id: 'out-firefox',
    group: 'outside',
    name: 'Installed Firefox',
    kind: 'WebDriver BiDi',
    x: 1020,
    y: 1070,
    plain: 'A Firefox already on the machine.',
  },

  // Tests and tooling
  {
    id: 'tool-cef-tests',
    group: 'tooling',
    name: 'CEF regression suite',
    kind: 'the real engine',
    x: 1350,
    y: 1130,
    plain:
      'Runs the real engine end to end, frames, sound, processes and failures, and writes strict reports.',
    paths: ['tests/cef'],
  },
  {
    id: 'tool-sdk-tests',
    group: 'tooling',
    name: 'SDK tests',
    kind: 'unit and package',
    x: 1595,
    y: 1130,
    plain:
      'Unit tests, integrations and the check that the installed package builds cleanly in other projects.',
    paths: [`${sdk}/tests`, `${sdk}/tools`],
  },
  {
    id: 'tool-model-checking',
    group: 'tooling',
    name: 'Model checking',
    kind: 'every order of events',
    x: 1840,
    y: 1130,
    plain:
      'Chromium reports on a page from several processes, in no fixed order. These programs try the orders on the engine’s own iframe and request code.',
    paths: ['model-checking'],
    doc: docs.how,
  },
  {
    id: 'tool-benchmarks',
    group: 'tooling',
    name: 'Benchmarks',
    kind: 'against other tools',
    x: 2085,
    y: 1130,
    plain: 'Measures Suitecut against other browser tools on real pages and tasks.',
    paths: ['benchmarks'],
    doc: docs.benchmarks,
  },
  {
    id: 'tool-scripts',
    group: 'tooling',
    name: 'Build and release',
    kind: 'fetch, build, sign',
    x: 2330,
    y: 1130,
    plain:
      'Fetches the pinned CEF, builds FFmpeg and other dependencies, signs and packages the runtime and the Mac embed kit. Every pull request is built and tested on Linux, and main on Linux and macOS.',
    tech: 'The engine’s CMake files and the pins of what it is built from, the scripts, and GitHub Actions: pull requests build and test on Linux, main on Linux and macOS.',
    paths: [
      'scripts',
      '.github/workflows',
      '.github/dependabot.yml',
      'native/browser/CMakeLists.txt',
      'native/browser/cmake',
      'native/browser/libyuv-build.json',
      'native/browser/macos-ffmpeg.json',
      'native/browser/macos-kit-deps.json',
      'native/resource-policy',
    ],
  },
  {
    id: 'tool-docs',
    group: 'tooling',
    name: 'Docs and this site',
    kind: 'how it all works',
    x: 2575,
    y: 1130,
    plain: 'Design notes, internals and release notes, and the website you are reading.',
    paths: [
      'docs',
      'README.md',
      'CHANGELOG.md',
      'CONTRIBUTING.md',
      'RELEASING.md',
      'SECURITY.md',
      'native/README.md',
      'native/browser/README.md',
      'native/browser/ARCHITECTURE.md',
      'native/browser/LIMITS.md',
      `${sdk}/README.md`,
      `${sdk}/ARCHITECTURE.md`,
      'site',
    ],
  },
]

export const links: readonly Link[] = [
  { from: 'you-app', to: 'sdk-embed', label: 'links it', both: true },
  { from: 'you-code', to: 'sdk-c', label: 'C' },
  { from: 'you-code', to: 'sdk-cpp', label: 'C++' },
  { from: 'you-agent', to: 'sdk-cli', label: 'MCP' },
  { from: 'sdk-cli', to: 'sdk-agent' },
  { from: 'sdk-agent', to: 'sdk-cpp' },
  { from: 'sdk-c', to: 'sdk-transport' },
  { from: 'sdk-cpp', to: 'sdk-transport' },
  { from: 'sdk-embed', to: 'session', label: 'Unix socket' },
  { from: 'session', to: 'engine-protocol', label: 'starts it' },
  { from: 'sdk-transport', to: 'engine-protocol', label: 'pipes', route: { lane: 315 } },
  { from: 'sdk-transport', to: 'sdk-chromium' },
  { from: 'sdk-transport', to: 'sdk-firefox' },
  { from: 'sdk-chromium', to: 'sdk-wire', route: { side: 1290 } },
  { from: 'sdk-firefox', to: 'sdk-wire' },
  { from: 'sdk-wire', to: 'out-chrome', label: 'CDP pipe' },
  { from: 'sdk-wire', to: 'out-firefox', label: 'BiDi' },
  { from: 'shared', to: 'sdk-firefox', dashed: true },
  { from: 'engine-protocol', to: 'engine-runtime' },
  { from: 'engine-runtime', to: 'engine-page' },
  { from: 'engine-page', to: 'engine-process' },
  { from: 'engine-process', to: 'engine-app' },
  { from: 'engine-page', to: 'engine-dom', route: 'h' },
  { from: 'engine-page', to: 'engine-input', route: 'h' },
  { from: 'engine-page', to: 'engine-network', route: 'h' },
  { from: 'engine-page', to: 'engine-media', route: 'h' },
  { from: 'engine-runtime', to: 'engine-context', route: 'h' },
  { from: 'engine-page', to: 'cef', label: 'callbacks', route: 'h' },
  { from: 'engine-media', to: 'out-media' },
  {
    from: 'you-code',
    to: 'engine-protocol',
    label: 'JSON in, packets out',
    dashed: true,
    route: { lane: 20 },
    view: 'direct',
  },
]

/** How you use a part, shown highlighted beside it. */
export const examples: Readonly<Record<string, Example>> = {
  'you-agent': { lang: 'json', code: snippets.mcpConfig },
  'sdk-embed': { lang: 'c', code: snippets.embedCode },
  'sdk-c': { lang: 'c', code: snippets.cCode },
  'sdk-cpp': { lang: 'cpp', code: snippets.cppCode },
  'sdk-agent': { lang: 'cpp', code: snippets.agentCode },
  'sdk-cli': { lang: 'bash', code: `${snippets.controlStart}\n${snippets.cliCode}` },
  'sdk-build': { lang: 'cmake', code: snippets.clientStart },
  'sdk-chromium': {
    lang: 'cpp',
    code: `auto browser = suitecut::Browser::launch_chromium(options);
auto page = browser.main_page();
page.navigate("https://example.com/");`,
  },
  'sdk-firefox': {
    lang: 'cpp',
    code: `auto browser = suitecut::Browser::launch_firefox(options);
auto page = browser.main_page();
page.navigate("https://example.com/");`,
  },
  'engine-protocol': { lang: 'json', code: snippets.engineProtocol },
  'engine-media': {
    lang: 'cpp',
    code: `auto started = page.command("recording", Json{
    {"action", "start"}, {"outputPath", "/tmp/page.webm"},
    {"framesPerSecond", 30}, {"width", 1280}, {"height", 720},
    {"audio", true}});
// ...
page.command("recording", Json{
    {"action", "stop"}, {"recordingId", started.at("id")}});`,
  },
  'engine-app': { lang: 'bash', code: snippets.engineStart },
  session: {
    lang: 'bash',
    code: `suitecut-session --session NAME --session-dir DIR \\
  --browser KIT/suitecut-browser.app/Contents/MacOS/suitecut-browser --profile DIR start`,
  },
}

export interface View {
  readonly id: string
  readonly name: string
  readonly line: string
  /** The parts this way of using Suitecut goes through, in order. */
  readonly parts: readonly string[]
  readonly code: readonly (Example & { readonly label: string })[]
}

/** The ways to use Suitecut, each lit as a path through the map. */
export const views: readonly View[] = [
  {
    id: 'sdk',
    name: 'SDK',
    line: 'Drive pages from your own C++ or C program.',
    parts: [
      'you-code',
      'sdk-cpp',
      'sdk-c',
      'sdk-transport',
      'sdk-chromium',
      'sdk-firefox',
      'sdk-wire',
      'engine-protocol',
      'out-chrome',
      'out-firefox',
    ],
    code: [
      { label: 'C++', lang: 'cpp', code: snippets.cppCode },
      { label: 'C', lang: 'c', code: snippets.cCode },
      { label: 'CMake', lang: 'cmake', code: snippets.clientStart },
    ],
  },
  {
    id: 'embed',
    name: 'Embed',
    line: 'A real browser tab inside your Mac app.',
    parts: [
      'you-app',
      'sdk-embed',
      'session',
      'engine-protocol',
      'engine-runtime',
      'engine-page',
      'cef',
    ],
    code: [
      { label: 'C', lang: 'c', code: snippets.embedCode },
      { label: 'Kit', lang: 'bash', code: snippets.kitStart },
    ],
  },
  {
    id: 'direct',
    name: 'Direct',
    line: 'Run the engine app yourself and send it JSON commands and read its packets.',
    parts: [
      'you-code',
      'engine-protocol',
      'engine-runtime',
      'engine-page',
      'engine-process',
      'engine-app',
      'cef',
    ],
    code: [
      { label: 'Commands', lang: 'json', code: snippets.engineProtocol },
      { label: 'Build', lang: 'bash', code: snippets.engineStart },
    ],
  },
  {
    id: 'agent',
    name: 'Agent',
    line: 'Let an AI agent use pages through MCP.',
    parts: ['you-agent', 'sdk-cli', 'sdk-agent', 'sdk-cpp', 'sdk-transport', 'engine-protocol'],
    code: [
      { label: 'MCP', lang: 'json', code: snippets.mcpConfig },
      { label: 'CLI', lang: 'bash', code: `${snippets.controlStart}\n${snippets.cliCode}` },
    ],
  },
]
