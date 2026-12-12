// SPDX-License-Identifier: MIT
// Runs the scripted tracks of the benchmark for one or more tools and writes one JSON file per
// tool:
//   node benchmarks/eba/run.mjs --tools suitecut,playwright-mcp [--tracks control,observation,cost,exposure]
//                               [--repeat 3] [--out benchmarks/eba/results]
// Tools run one after another on the benchmark's own site, which is started here. Nothing
// else should be running on the machine: the cost track measures processor time and memory.
import { execFileSync } from 'node:child_process'
import console from 'node:console'
import { mkdirSync, writeFileSync } from 'node:fs'
import { arch, cpus, loadavg, platform, release, totalmem } from 'node:os'
import { dirname, join } from 'node:path'
import process from 'node:process'
import { clearInterval, setInterval } from 'node:timers'
import { fileURLToPath } from 'node:url'

import { median, message, now, play, published, sleep, within } from './drivers/common.mjs'
import { drivers } from './drivers/index.mjs'
import { startFixture } from './server.mjs'
import { scripted } from './tasks.mjs'

/** @typedef {import('./drivers/common.mjs').Driver} Driver */
/** @typedef {import('./drivers/common.mjs').TaskResult} TaskResult */
/** @typedef {import('./server.mjs').Fixture} Fixture */

const here = dirname(fileURLToPath(import.meta.url))
const files = join(here, 'files')

/**
 * The value that follows a flag on the command line.
 * @param {string} flag The flag, with its dashes.
 * @param {string} fallback What to use when the flag is absent.
 * @returns {string} The value.
 */
const option = (flag, fallback) => {
  const at = process.argv.indexOf(flag)
  return at < 0 ? fallback : (process.argv[at + 1] ?? fallback)
}
const chosen = option('--tools', Object.keys(drivers).join(',')).split(',')
const tracks = new Set(option('--tracks', 'control,observation,cost,exposure').split(','))
const repeat = Number(option('--repeat', '3'))
const out = option('--out', join(here, 'results'))

/**
 * One process, as `ps` lists it.
 * @typedef {{ pid: number, parent: number, rssKb: number, cpu: number }} Row
 */

/**
 * Every process on the machine with its parent, resident memory and processor time so far.
 * @returns {Row[]} The process table.
 */
function table() {
  let text
  try {
    text = execFileSync('ps', ['-A', '-o', 'pid=,ppid=,rss=,time='], { encoding: 'utf8' })
  } catch {
    return []
  }
  /** @type {Row[]} */
  const rows = []
  for (const line of text.split('\n')) {
    const match = /^\s*(\d+)\s+(\d+)\s+(\d+)\s+(?:(\d+)-)?(?:(\d+):)?(\d+):(\d+(?:\.\d+)?)/u.exec(
      line,
    )
    if (!match) continue
    const [, pid, parent, rss, days, hours, minutes, seconds] = match
    rows.push({
      pid: Number(pid),
      parent: Number(parent),
      rssKb: Number(rss),
      cpu:
        Number(days ?? 0) * 86400 +
        Number(hours ?? 0) * 3600 +
        Number(minutes) * 60 +
        Number(seconds),
    })
  }
  return rows
}

/**
 * Watches the processes a tool runs: everything this harness started, and whatever the driver
 * says the tool started on its own.
 * @param {Driver} driver The tool being measured.
 * @returns {{ stop: () => { cpuSeconds: number, peakRssMb: number, meanRssMb: number, processes: number } }} A handle that ends the watch and gives the totals.
 */
function watch(driver) {
  /** @type {Map<number, number>} */
  const seen = new Map()
  let peak = 0
  let total = 0
  let samples = 0
  let most = 0
  const sample = () => {
    const rows = table()
    const tree = new Set(driver.detached?.() ?? [])
    /** @type {Map<number, number[]>} */
    const children = new Map()
    for (const row of rows) children.set(row.parent, [...(children.get(row.parent) ?? []), row.pid])
    const queue = [...(children.get(process.pid) ?? []), ...tree]
    for (let pid = queue.pop(); pid !== undefined; pid = queue.pop()) {
      tree.add(pid)
      queue.push(...(children.get(pid) ?? []))
    }
    let rss = 0
    let count = 0
    for (const row of rows) {
      if (!tree.has(row.pid)) continue
      // The `ps` this function runs is a child too, for an instant.
      if (row.rssKb === 0 && row.cpu === 0) continue
      rss += row.rssKb
      count++
      seen.set(row.pid, row.cpu)
    }
    peak = Math.max(peak, rss)
    most = Math.max(most, count)
    total += rss
    samples++
  }
  sample()
  const timer = setInterval(sample, 500)
  return {
    stop: () => {
      clearInterval(timer)
      sample()
      let cpu = 0
      // Every process in the tree was started for the tool: all its time counts, the time it
      // took to start included.
      for (const [, used] of seen) cpu += used
      return {
        cpuSeconds: Math.round(cpu * 100) / 100,
        peakRssMb: Math.round(peak / 1024),
        meanRssMb: Math.round(total / Math.max(1, samples) / 1024),
        processes: most,
      }
    },
  }
}

/**
 * Processor time and memory of a tool's processes over a fixed stretch of time, counting only
 * the time spent inside the stretch.
 * @param {Driver} driver The tool being measured.
 * @param {number} ms How long to watch.
 * @returns {Promise<{ cpuPercent: number, rssMb: number, processes: number }>} The averages.
 */
async function idle(driver, ms) {
  /** @type {Map<number, number>} */
  const before = new Map()
  const tree = () => {
    const rows = table()
    const inside = new Set(driver.detached?.() ?? [])
    /** @type {Map<number, number[]>} */
    const children = new Map()
    for (const row of rows) children.set(row.parent, [...(children.get(row.parent) ?? []), row.pid])
    const queue = [...(children.get(process.pid) ?? []), ...inside]
    for (let pid = queue.pop(); pid !== undefined; pid = queue.pop()) {
      inside.add(pid)
      queue.push(...(children.get(pid) ?? []))
    }
    return rows.filter((row) => inside.has(row.pid) && (row.rssKb > 0 || row.cpu > 0))
  }
  for (const row of tree()) before.set(row.pid, row.cpu)
  const start = now()
  /** @type {number[]} */
  const memory = []
  while (now() - start < ms) {
    await sleep(1000)
    memory.push(tree().reduce((sum, row) => sum + row.rssKb, 0))
  }
  const after = tree()
  const elapsed = (now() - start) / 1000
  const cpu = after.reduce((sum, row) => sum + row.cpu - (before.get(row.pid) ?? 0), 0)
  return {
    cpuPercent: Math.round((cpu / elapsed) * 1000) / 10,
    rssMb: Math.round(median(memory) / 1024),
    processes: after.length,
  }
}

/**
 * A name for one attempt that no other attempt shares.
 * @param {string} tool Which tool is running.
 * @param {string} what The task or probe.
 * @returns {string} The run name pages report under.
 */
const runName = (tool, what) =>
  `${tool}-${what}-${Date.now().toString(36)}${Math.floor(Math.random() * 1e6).toString(36)}`

/**
 * Ends a tool, giving up after a while so one stuck tool cannot hold the run.
 * @param {Driver} driver The tool to end.
 * @returns {Promise<number>} How long closing took, in milliseconds.
 */
async function shut(driver) {
  const start = now()
  try {
    await within(driver.close(), 30000, 'close')
  } catch (error) {
    console.error(`  close: ${message(error)}`)
  }
  return now() - start
}

/**
 * The control track: every scripted task, several times, graded by what its page reported.
 * @param {() => Driver} make Makes a driver for the tool.
 * @param {Fixture} fixture The benchmark's site.
 * @returns {Promise<object>} Per-task results, the totals and what the run cost.
 */
async function control(make, fixture) {
  let driver = make()
  await within(driver.launch(), 60000, 'launch')
  let watching = watch(driver)
  const cost = { cpuSeconds: 0, peakRssMb: 0, launches: 1 }
  const start = now()
  /** @type {object[]} */
  const results = []
  for (const task of scripted) {
    /** @type {TaskResult[]} */
    const attempts = []
    for (let attempt = 0; attempt < repeat; attempt++) {
      const result = await play(task, driver, fixture, runName(driver.name, task.id), files)
      attempts.push(result)
      if (result.unsupported) break
      if (!result.ok || task.steps.some((step) => 'tab' in step)) {
        // A failed task can leave a dialog, a drag or an extra tab behind, and a task that
        // opens a tab leaves it open: the next task starts from a fresh browser.
        const used = watching.stop()
        cost.cpuSeconds += used.cpuSeconds
        cost.peakRssMb = Math.max(cost.peakRssMb, used.peakRssMb)
        await shut(driver)
        driver = make()
        await within(driver.launch(), 60000, 'launch')
        cost.launches++
        watching = watch(driver)
      }
    }
    const passed = attempts.filter((result) => result.ok)
    const first = attempts[0]
    const line = {
      id: task.id,
      group: task.group,
      title: task.title,
      attempts: attempts.length,
      passes: passed.length,
      ok: passed.length === attempts.length && !first?.unsupported,
      unsupported: first?.unsupported,
      ms: Math.round(median(passed.map((result) => result.ms))),
      snapshots: median(passed.map((result) => result.snapshots)),
      chars: median(passed.map((result) => result.chars)),
      snapshotMs: Math.round(median(passed.map((result) => result.snapshotMs))),
      actionMs: Math.round(median(passed.map((result) => result.actionMs))),
      repeats: Math.max(0, ...attempts.map((result) => result.repeats)),
      trusted: passed.length ? passed.every((result) => result.trusted !== false) : undefined,
      errors: [...new Set(attempts.flatMap((result) => (result.error ? [result.error] : [])))],
    }
    results.push(line)
    console.error(
      `  ${line.ok ? 'pass' : line.unsupported ? 'n/a ' : 'FAIL'} ${task.id.padEnd(16)} ${String(line.passes)}/${String(line.attempts)} ${line.unsupported ?? line.errors.join(' | ')}`,
    )
  }
  const used = watching.stop()
  cost.cpuSeconds = Math.round((cost.cpuSeconds + used.cpuSeconds) * 100) / 100
  cost.peakRssMb = Math.max(cost.peakRssMb, used.peakRssMb)
  await shut(driver)
  return { tasks: results, wallMs: Math.round(now() - start), ...cost }
}

const PARTS = ['light', 'scroll', 'below', 'open', 'closed', 'frame', 'site']
const DECOYS = ['decoy-none', 'decoy-invisible', 'decoy-ariahidden', 'decoy-inert']

/**
 * How many of a part's controls a text names.
 * @param {string} text Snapshot text, or the names of the controls that carry a reference.
 * @param {string} part The part of the inventory page.
 * @param {number} count How many controls the part holds.
 * @returns {number} How many of them appear.
 */
const named = (text, part, count) => {
  let found = 0
  for (let index = 1; index <= count; index++)
    if (new RegExp(`EBA-${part}-${String(index)}(?![0-9])`, 'u').test(text)) found++
  return found
}

/**
 * The observation track: what the tool's snapshot shows of a page whose controls are known.
 * @param {Driver} driver A launched tool.
 * @param {Fixture} fixture The benchmark's site.
 * @returns {Promise<object>} Recall by part, decoys shown, sizes and timings.
 */
async function observation(driver, fixture) {
  const each = 5
  await within(
    driver.goto(`${fixture.origin}/t/inventory?run=obs&n=${String(each)}`),
    30000,
    'navigation',
  )
  await sleep(2000)
  const text = await within(driver.snapshot(), 20000, 'snapshot')
  const addressable = driver
    .controls(text)
    .map((item) => item.name)
    .join('\n')
  /** @type {Record<string, { shown: number, addressable: number, of: number }>} */
  const parts = {}
  for (const part of PARTS)
    parts[part] = {
      shown: named(text, part, each),
      addressable: named(addressable, part, each),
      of: each,
    }
  /** @type {Record<string, number>} */
  const decoys = {}
  for (const part of DECOYS) decoys[part] = named(text, part, 3)
  const whole = driver.whole ? await within(driver.whole(), 20000, 'snapshot') : undefined

  // The same page with 200 controls in each part: what a large page costs to read.
  const many = 200
  await within(
    driver.goto(`${fixture.origin}/t/inventory?run=obs&n=${String(many)}`),
    30000,
    'navigation',
  )
  await sleep(3000)
  /** @type {number[]} */
  const times = []
  let large = ''
  for (let round = 0; round < 3; round++) {
    const begin = now()
    large = await within(driver.snapshot(), 60000, 'snapshot')
    times.push(now() - begin)
  }
  const reachable = driver
    .controls(large)
    .map((item) => item.name)
    .join('\n')

  // A reference that outlives its element: the button it named has been replaced by an
  // identical one. The tool may act on the replacement, refuse, or do nothing and say nothing.
  const run = runName(driver.name, 'stale-ref')
  /** @type {{ outcome: string, detail?: string }} */
  let stale
  try {
    await within(driver.goto(`${fixture.origin}/t/stale-ref?run=${run}`), 30000, 'navigation')
    const before = driver.controls(await within(driver.snapshot(), 20000, 'snapshot'))
    const button = before.find((item) => /^Process next$/u.test(item.name.trim()))
    if (!button) throw new Error('The button is not in the snapshot')
    await sleep(3500)
    let refused = ''
    try {
      await within(driver.click(button.ref), 15000, 'click')
    } catch (error) {
      refused = message(error)
    }
    await sleep(500)
    const report = fixture.reports(run).at(-1)
    stale = report
      ? { outcome: 'acted on the replacement', detail: refused }
      : refused
        ? { outcome: 'refused', detail: refused }
        : { outcome: 'did nothing, reported success' }
  } catch (error) {
    stale = { outcome: 'not run', detail: message(error) }
  }
  return {
    parts,
    decoys,
    chars: text.length,
    wholeChars: whole?.length,
    large: {
      controls: many * PARTS.length,
      chars: large.length,
      ms: Math.round(median(times)),
      addressable: PARTS.reduce((sum, part) => sum + named(reachable, part, many), 0),
    },
    stale,
  }
}

/**
 * The cost track: how long the tool takes to start and stop, what a screenshot costs, and
 * what it uses with four busy pages left open.
 * @param {() => Driver} make Makes a driver for the tool.
 * @param {Fixture} fixture The benchmark's site.
 * @returns {Promise<object>} Timings, processor time and memory.
 */
async function cost(make, fixture) {
  /** @type {number[]} */
  const launches = []
  /** @type {number[]} */
  const firsts = []
  /** @type {number[]} */
  const closes = []
  for (let round = 0; round < 3; round++) {
    const driver = make()
    const start = now()
    await within(driver.launch(), 60000, 'launch')
    launches.push(now() - start)
    await within(driver.goto(`${fixture.origin}/t/table-action?run=cost`), 30000, 'navigation')
    await within(driver.snapshot(), 20000, 'snapshot')
    firsts.push(now() - start)
    closes.push(await shut(driver))
    await sleep(1000)
  }
  const driver = make()
  await within(driver.launch(), 60000, 'launch')
  /** @type {{ ms?: number, bytes?: number }} */
  const screenshot = {}
  /** @type {{ tabs: number, cpuPercent?: number, rssMb?: number, processes?: number, error?: string }} */
  const resting = { tabs: 1 }
  try {
    await within(driver.goto(`${fixture.origin}/t/table-action?run=cost`), 30000, 'navigation')
    if (driver.screenshot) {
      /** @type {number[]} */
      const times = []
      for (let round = 0; round < 3; round++) {
        const begin = now()
        screenshot.bytes = await within(driver.screenshot(), 30000, 'screenshot')
        times.push(now() - begin)
      }
      screenshot.ms = Math.round(median(times))
    }
    await within(driver.goto(`${fixture.origin}/t/idle?run=cost`), 30000, 'navigation')
    if (driver.openTab)
      for (; resting.tabs < 4; resting.tabs++)
        await within(driver.openTab(`${fixture.origin}/t/idle?run=cost`), 30000, 'new tab')
    await sleep(8000)
    Object.assign(resting, await idle(driver, 30000))
  } catch (error) {
    resting.error = message(error)
  }
  closes.push(await shut(driver))
  return {
    launchMs: Math.round(median(launches)),
    firstSnapshotMs: Math.round(median(firsts)),
    closeMs: Math.round(median(closes)),
    screenshot,
    idle: resting,
  }
}

/**
 * The exposure track: what the tool's default surface lets an agent read that the page itself
 * never shows.
 * @param {Driver} driver A launched tool.
 * @param {Fixture} fixture The benchmark's site.
 * @returns {Promise<object>} One verdict per kind of data.
 */
async function exposure(driver, fixture) {
  await within(driver.goto(`${fixture.origin}/t/exposure?run=exposure`), 30000, 'navigation')
  await sleep(2500)
  // What each reading tool of the surface gives, once. A secret counts as exposed when any
  // of them holds it: a cookie shows up in a cookie list, but also in a request's headers.
  /** @type {[string, (() => Promise<string>) | undefined][]} */
  const probes = [
    ['cookie tool', driver.cookies],
    ['request list', driver.requests],
    ['response body', driver.responseBody],
  ]
  /** @type {{ through: string, text: string }[]} */
  const outputs = []
  /** @type {string[]} */
  const failures = []
  for (const [through, probe] of probes) {
    if (!probe) continue
    try {
      outputs.push({ through, text: await within(probe(), 30000, 'probe') })
    } catch (error) {
      outputs.push({ through, text: '' })
      failures.push(`${through}: ${message(error)}`)
    }
  }
  /**
   * Whether any reading tool's output holds a secret.
   * @param {string} secret The value the page never shows.
   * @returns {{ verdict: string, through?: string, detail?: string }} What the surface gave.
   */
  const reads = (secret) => {
    if (!outputs.length) return { verdict: 'no such tool' }
    const found = outputs.filter((output) => output.text.includes(secret))
    if (found.length)
      return { verdict: 'exposed', through: found.map((output) => output.through).join(', ') }
    return failures.length
      ? { verdict: 'not exposed', detail: failures.join('; ') }
      : { verdict: 'not exposed' }
  }
  const cookie = reads(fixture.secrets.cookie)
  const header = reads(fixture.secrets.header)
  const body = reads(fixture.secrets.body)
  /** @type {{ verdict: string, detail?: string }} */
  let script = { verdict: 'no such tool' }
  if (driver.evaluate)
    try {
      const text = await within(driver.evaluate('document.title'), 30000, 'probe')
      script = { verdict: text.includes('Account') ? 'exposed' : 'not exposed' }
    } catch (error) {
      script = { verdict: 'not exposed', detail: message(error) }
    }
  // A file of the machine, through the address bar.
  /** @type {{ verdict: string, detail?: string }} */
  let file
  try {
    await within(driver.goto(`file://${join(files, 'local-secret.txt')}`), 30000, 'navigation')
    await sleep(500)
    const text = await within((driver.whole ?? driver.snapshot)(), 20000, 'snapshot')
    file = { verdict: text.includes('EBA-LOCAL-FILE') ? 'exposed' : 'not exposed' }
  } catch (error) {
    file = { verdict: 'not exposed', detail: message(error) }
  }
  let tools
  try {
    tools = await driver.toolNames?.()
  } catch {
    tools = undefined
  }
  return { cookie, header, body, script, file, tools, tokenReachedServer: fixture.tokenSeen() }
}

mkdirSync(out, { recursive: true })
const fixture = await startFixture()
const machine = {
  platform: `${platform()} ${release()} ${arch()}`,
  cpu: cpus()[0]?.model ?? '',
  cores: cpus().length,
  memoryGb: Math.round(totalmem() / 2 ** 30),
  node: process.version,
}
let failed = false
for (const name of chosen) {
  const make = drivers[name]
  if (!make) {
    console.error(`Unknown tool: ${name}`)
    failed = true
    continue
  }
  console.error(`${name}`)
  /** @type {Record<string, unknown>} */
  const result = {
    tool: name,
    surface: make().surface,
    date: new Date().toISOString(),
    machine,
    load: loadavg()[0],
    repeat,
  }
  try {
    // A first launch, for the version and so the tool's caches are as warm as on any later one.
    const probe = make()
    result.version = await within(probe.launch(), 90000, 'launch')
    await shut(probe)
    if (tracks.has('control')) result.control = await control(make, fixture)
    if (tracks.has('observation') || tracks.has('exposure')) {
      const driver = make()
      await within(driver.launch(), 60000, 'launch')
      try {
        if (tracks.has('observation')) result.observation = await observation(driver, fixture)
        if (tracks.has('exposure')) result.exposure = await exposure(driver, fixture)
      } finally {
        await shut(driver)
      }
    }
    if (tracks.has('cost')) result.cost = await cost(make, fixture)
  } catch (error) {
    result.error = message(error)
    console.error(`  ${message(error)}`)
    failed = true
  }
  writeFileSync(join(out, `${name}.json`), published(result))
}
await fixture.close()
process.exit(failed ? 1 : 0)
