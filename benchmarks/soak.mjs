// SPDX-License-Identifier: MIT
// A leak soak for suitecut on its own:
//   node benchmarks/soak.mjs [--cycles 300] [--every 10] [--out FILE.json]
// One control CLI and one engine repeat the same work against a page this
// script serves from 127.0.0.1, so nothing depends on the network: load a new
// document with its stylesheet, script, images and ten fetches, read both
// outlines, take a screenshot, click, then open and close a page in the
// profile and one in an incognito context. Every `--every` cycles it records
// each process's memory, open descriptors and threads. Work that repeats
// should level off; what keeps rising is the leak. The report gives the growth
// per cycle over the second half of the run, after caches have filled.
import { spawn } from 'node:child_process'
import console from 'node:console'
import { readdirSync, readFileSync, writeFileSync } from 'node:fs'
import { createServer } from 'node:http'
import { dirname, resolve } from 'node:path'
import { performance } from 'node:perf_hooks'
import process from 'node:process'
import { createInterface } from 'node:readline'
import { fileURLToPath } from 'node:url'
import { parseArgs } from 'node:util'

import * as z from 'zod'

const now = () => performance.now()

/**
 * The middle value, as each measurement is summarized.
 * @param {number[]} values Samples.
 * @returns {number} Their median.
 */
const median = (values) => {
  const sorted = [...values].sort((a, b) => a - b)
  return sorted[Math.floor(sorted.length / 2)] ?? Number.NaN
}

/**
 * Lines of the form `- role "name" ... Ref=X`, as suitecut prints them.
 * @param {string} snapshot The snapshot text.
 * @returns {{ role: string, name: string, ref: string }[]} Every element with a ref.
 */
function refs(snapshot) {
  const found = []
  for (const match of snapshot.matchAll(
    /^\s*- ([\w-]+)(?: "((?:[^"\\]|\\.)*)")?[^\n]*?\bref=([A-Za-z0-9]+)/gmu,
  )) {
    let name = match[2] ?? ''
    try {
      name = String(JSON.parse(`"${name}"`))
    } catch {
      // Keep the raw text when the name is not a JSON string.
    }
    found.push({ role: match[1] ?? '', name, ref: match[3] ?? '' })
  }
  return found
}

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..')
const { values } = parseArgs({
  options: {
    cycles: { type: 'string', default: '300' },
    every: { type: 'string', default: '10' },
    out: { type: 'string' },
  },
})
if (process.platform !== 'linux') throw new Error('The soak reads /proc, so it runs on Linux')
const cycles = Number(values.cycles)
const every = Number(values.every)
if (!Number.isInteger(cycles) || cycles < 1 || !Number.isInteger(every) || every < 1)
  throw new Error('--cycles and --every take a whole number of 1 or more')
const control = resolve(
  process.env.SUITECUT_CONTROL ??
    resolve(root, '.suitecut/native-client-bench/suitecut-native-control'),
)
// On Linux, where this runs, the engine is the executable itself, not an app bundle.
const engine = resolve(
  process.env.SUITECUT_BROWSER ?? resolve(root, '.suitecut/native-build/suitecut-browser'),
)

// The page: a few hundred controls and paragraphs, and subresources no cache
// may keep, so every cycle parses, fetches and paints the same amount again.
const filler = 'The quick brown fox jumps over the lazy dog. '.repeat(8)
const page = (/** @type {string} */ id) => `<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>Soak ${id}</title>
<link rel="stylesheet" href="/style.css?${id}"></head><body>
<h1>Soak page ${id}</h1>
<nav>${Array.from({ length: 200 }, (_, n) => `<a href="/page/${id}-${String(n)}">Link ${String(n)}</a>`).join(' ')}</nav>
<form><label>Name <input name="name"></label><label>Mail <input type="email" name="mail"></label>
<select name="pick">${Array.from({ length: 30 }, (_, n) => `<option>Choice ${String(n)}</option>`).join('')}</select></form>
${Array.from({ length: 40 }, (_, n) => `<button type="button">Add row ${String(n)}</button>`).join('')}
${Array.from({ length: 8 }, (_, n) => `<img alt="Tile ${String(n)}" width="64" height="64" src="/tile/${String(n)}.svg?${id}">`).join('')}
${Array.from({ length: 30 }, (_, n) => `<p>Paragraph ${String(n)}. ${filler}</p>`).join('')}
<ul id="rows"></ul><script src="/app.js?${id}"></script></body></html>`
const script = `// ${'padding '.repeat(12000)}
const rows = document.getElementById('rows')
const add = (text) => rows.appendChild(Object.assign(document.createElement('li'), { textContent: text }))
for (const button of document.querySelectorAll('button')) button.addEventListener('click', () => add(button.textContent))
for (let n = 0; n < 10; n++) fetch('/data.json?' + n + location.pathname).then((reply) => reply.json()).then((data) => add('Loaded ' + data.items.length))
`
const data = JSON.stringify({
  items: Array.from({ length: 200 }, (_, n) => ({ n, text: filler })),
})
const server = createServer((request, reply) => {
  const path = (request.url ?? '/').split('?')[0] ?? '/'
  /** @type {[string, string]} */
  const [type, body] = path.startsWith('/page/')
    ? ['text/html; charset=utf-8', page(path.slice(6))]
    : path === '/style.css'
      ? ['text/css', `body{font:16px sans-serif}a{margin:2px}/*${'x'.repeat(40000)}*/`]
      : path === '/app.js'
        ? ['text/javascript', script]
        : path === '/data.json'
          ? ['application/json', data]
          : path.startsWith('/tile/')
            ? [
                'image/svg+xml',
                '<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" fill="teal"/></svg>',
              ]
            : ['text/plain', '']
  reply.writeHead(body ? 200 : 404, { 'content-type': type, 'cache-control': 'no-store' })
  reply.end(body)
})
await new Promise((done) => server.listen(0, '127.0.0.1', () => done(undefined)))
const address = server.address()
const origin = `http://127.0.0.1:${String(typeof address === 'object' ? address?.port : 0)}`

// `--tools core` is what agents get by default; see adapters/suitecut.mjs.
const child = spawn(control, ['--backend', 'cef', '--browser', engine, '--tools', 'core'], {
  stdio: ['pipe', 'pipe', 'inherit'],
})
/** @type {((line: string | Error) => void)[]} */
const waiting = []
createInterface({ input: child.stdout, crlfDelay: Infinity }).on('line', (line) => {
  if (line.startsWith('{')) waiting.shift()?.(line)
})
const exited = new Promise((done) => child.on('close', done))
void exited.then((code) => {
  for (const reply of waiting.splice(0))
    reply(new Error(`suitecut-native-control exited (${String(code)})`))
})
const Reply = z.object({
  ok: z.boolean(),
  error: z.object({ message: z.string() }).partial().optional(),
  result: z.unknown(),
})
/**
 * Sends one request and reads its reply.
 * @param {string} tool The native tool.
 * @param {Record<string, unknown>} args Its arguments.
 * @returns {Promise<unknown>} The reply's result.
 */
async function call(tool, args = {}) {
  /** @type {string} */
  const line = await new Promise((done, fail) => {
    waiting.push((reply) => (reply instanceof Error ? fail(reply) : done(reply)))
    child.stdin.write(`${JSON.stringify({ tool, arguments: args })}\n`)
  })
  const reply = Reply.parse(JSON.parse(line))
  if (!reply.ok) throw new Error(`suitecut ${tool}: ${String(reply.error?.message)}`)
  return reply.result
}

/** @typedef {{ count: number, kib: number, fds: number, threads: number }} Usage */
/**
 * A file's text, or nothing when the process has gone.
 * @param {string} path The file.
 * @returns {string} Its text.
 */
const read = (path) => {
  try {
    return readFileSync(path, 'utf8')
  } catch {
    return ''
  }
}
/**
 * Every process the CLI started, grouped by what it is: the CLI itself, the
 * engine's browser process, and Chromium's renderers, GPU process and
 * utilities. Memory is proportional set size, so pages two processes share are
 * counted once.
 * @returns {Record<string, Usage>} Usage by kind.
 */
function usage() {
  /** @type {Map<number, number[]>} */
  const children = new Map()
  for (const entry of readdirSync('/proc')) {
    const pid = Number(entry)
    if (!Number.isInteger(pid)) continue
    const parent = Number(read(`/proc/${entry}/stat`).split(') ').at(-1)?.split(' ')[1])
    children.set(parent, [...(children.get(parent) ?? []), pid])
  }
  /** @type {Record<string, Usage>} */
  const kinds = {}
  const stack = [child.pid ?? -1]
  while (stack.length) {
    const pid = stack.pop() ?? -1
    stack.push(...(children.get(pid) ?? []))
    // Chromium's child processes rewrite their arguments as one space-separated string.
    const command = read(`/proc/${String(pid)}/cmdline`).split(/[\0 ]/u)
    const kind =
      pid === child.pid
        ? 'control'
        : (command.find((word) => word.startsWith('--type='))?.slice(7) ?? 'browser')
    const pss = /^Pss:\s+(\d+)/mu.exec(read(`/proc/${String(pid)}/smaps_rollup`))
    const threads = /^Threads:\s+(\d+)/mu.exec(read(`/proc/${String(pid)}/status`))
    let fds = 0
    try {
      fds = readdirSync(`/proc/${String(pid)}/fd`).length
    } catch {
      // The process exited between the listing and this read.
    }
    const total = (kinds[kind] ??= { count: 0, kib: 0, fds: 0, threads: 0 })
    total.count++
    total.kib += Number(pss?.[1] ?? 0)
    total.fds += fds
    total.threads += Number(threads?.[1] ?? 0)
  }
  return kinds
}
/**
 * CPU seconds the CLI and everything under it have used, including children
 * that have exited and been reaped.
 * @returns {number} User and system time.
 */
function cpuSeconds() {
  const seen = new Set()
  let total = 0
  const stack = [child.pid ?? -1]
  /** @type {Map<number, number[]>} */
  const children = new Map()
  for (const entry of readdirSync('/proc')) {
    const pid = Number(entry)
    if (!Number.isInteger(pid)) continue
    const fields = read(`/proc/${entry}/stat`).split(') ').at(-1)?.split(' ') ?? []
    children.set(Number(fields[1]), [...(children.get(Number(fields[1])) ?? []), pid])
  }
  while (stack.length) {
    const pid = stack.pop() ?? -1
    if (seen.has(pid)) continue
    seen.add(pid)
    stack.push(...(children.get(pid) ?? []))
    const fields =
      read(`/proc/${String(pid)}/stat`)
        .split(') ')
        .at(-1)
        ?.split(' ') ?? []
    // utime, stime, then cutime and cstime for reaped children.
    const ticks = [11, 12, 13, 14].reduce((sum, index) => sum + Number(fields[index] ?? 0), 0)
    if (Number.isFinite(ticks)) total += ticks / 100
  }
  return total
}
/**
 * The least-squares slope of `ys` over `xs`.
 * @param {number[]} xs Cycle numbers.
 * @param {number[]} ys A measurement at each.
 * @returns {number} Growth per cycle.
 */
function slope(xs, ys) {
  const mean = (/** @type {number[]} */ list) => list.reduce((a, b) => a + b, 0) / list.length
  const x0 = mean(xs)
  const y0 = mean(ys)
  const spread = xs.reduce((sum, x) => sum + (x - x0) ** 2, 0)
  return xs.reduce((sum, x, index) => sum + (x - x0) * ((ys[index] ?? 0) - y0), 0) / spread
}

/** @type {{ cycle: number, cpu: number, kinds: Record<string, Usage> }[]} */
const samples = []
/** @type {Record<string, number[]>} */
const timings = {
  load: [],
  outline: [],
  full: [],
  screenshot: [],
  click: [],
  page: [],
  incognito: [],
}
/**
 * Runs one step and records how long it took.
 * @template T
 * @param {string} name The step.
 * @param {() => Promise<T>} step What to run.
 * @returns {Promise<T>} Its result.
 */
async function timed(name, step) {
  const start = now()
  const result = await step()
  timings[name]?.push(now() - start)
  return result
}
const Outline = z.object({ outline: z.string() })
const Opened = z.object({ pageId: z.number() })
const started = now()
let failure = ''
try {
  await call('get', { kind: 'url' })
  for (let cycle = 0; cycle <= cycles; cycle++) {
    // The last cycle is always sampled, so the totals cover the whole run.
    if (cycle % every === 0 || cycle === cycles)
      samples.push({ cycle, cpu: cpuSeconds(), kinds: usage() })
    if (cycle === cycles) break
    const url = `${origin}/page/${String(cycle)}`
    await timed('load', () =>
      call('act', { action: 'navigate', url, response: 'none', timeoutMs: 30000 }),
    )
    const outline = await timed('outline', () =>
      call('observe', { interactive: true, timeoutMs: 30000 }),
    )
    await timed('full', () => call('observe', { timeoutMs: 30000 }))
    await timed('screenshot', () => call('observe', { mode: 'screenshot', timeoutMs: 30000 }))
    const button = refs(Outline.parse(outline).outline).find((item) => item.role === 'button')
    if (!button) throw new Error(`No button in the outline of ${url}`)
    await timed('click', () =>
      call('act', { action: 'click', ref: button.ref, response: 'none', timeoutMs: 5000 }),
    )
    for (const [name, incognito] of /** @type {const} */ ([
      ['page', false],
      ['incognito', true],
    ]))
      await timed(name, async () => {
        const opened = Opened.parse(await call('pages', { action: 'new', incognito, url }))
        await call('observe', { interactive: true, timeoutMs: 30000 })
        await call('pages', { action: 'close', pageId: opened.pageId })
      })
  }
} catch (error) {
  failure = error instanceof Error ? error.message : String(error)
}
const seconds = (now() - started) / 1000
child.stdin.end()
await exited
server.close()

const kinds = [...new Set(samples.flatMap((sample) => Object.keys(sample.kinds)))].sort()
console.log(`cycle  cpu s  ${kinds.map((kind) => `${kind} MiB/fds/threads`.padEnd(30)).join('')}`)
for (const sample of samples)
  console.log(
    `${String(sample.cycle).padStart(5)}  ${sample.cpu.toFixed(1).padStart(5)}  ${kinds
      .map((kind) => {
        const use = sample.kinds[kind]
        return (
          use
            ? `${(use.kib / 1024).toFixed(1)}/${String(use.fds)}/${String(use.threads)} (${String(use.count)})`
            : '-'
        ).padEnd(30)
      })
      .join('')}`,
  )
// Growth over the second half: the first half fills caches and code pages. A
// slope needs two samples, so a run too short to have a second half uses both ends.
const late = samples.slice(
  Math.max(0, Math.min(Math.floor(samples.length / 2), samples.length - 2)),
)
const xs = late.map((sample) => sample.cycle)
/** @type {Record<string, { kibPerCycle: number, fdsPerCycle: number, threadsPerCycle: number }>} */
const growth = {}
for (const kind of [...kinds, 'total']) {
  /**
   * One measurement across the late samples, for a kind or for all of them.
   * @param {keyof Usage} field Which measurement.
   * @returns {number[]} Its value at each late sample.
   */
  const series = (field) =>
    late.map((sample) =>
      kind === 'total'
        ? Object.values(sample.kinds).reduce((sum, use) => sum + use[field], 0)
        : (sample.kinds[kind]?.[field] ?? 0),
    )
  growth[kind] = {
    kibPerCycle: slope(xs, series('kib')),
    fdsPerCycle: slope(xs, series('fds')),
    threadsPerCycle: slope(xs, series('threads')),
  }
}
const first = samples[0]
const last = samples.at(-1)
const done = last?.cycle ?? 0
const summary = {
  cycles: done,
  seconds,
  cpuSecondsPerCycle: done ? ((last?.cpu ?? 0) - (first?.cpu ?? 0)) / done : 0,
  medianMs: Object.fromEntries(Object.entries(timings).map(([name, all]) => [name, median(all)])),
  growth,
  failure,
}
console.log(`\n${String(done)} cycles in ${seconds.toFixed(0)} s`)
console.log(`CPU per cycle: ${summary.cpuSecondsPerCycle.toFixed(3)} s`)
console.log(
  `Median ms: ${Object.entries(summary.medianMs)
    .map(([name, ms]) => `${name} ${ms.toFixed(0)}`)
    .join(', ')}`,
)
console.log('Growth per cycle over the second half:')
for (const [kind, rate] of Object.entries(growth))
  console.log(
    `  ${kind.padEnd(10)} ${rate.kibPerCycle.toFixed(1).padStart(8)} KiB  ${rate.fdsPerCycle.toFixed(3).padStart(7)} fds  ${rate.threadsPerCycle.toFixed(3).padStart(7)} threads`,
  )
if (values.out) writeFileSync(values.out, JSON.stringify({ summary, samples, timings }, null, 2))
if (failure) {
  console.error(`Soak stopped: ${failure}`)
  process.exitCode = 1
}
