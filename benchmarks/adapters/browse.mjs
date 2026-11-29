// SPDX-License-Identifier: MIT
// One cold browse session: node benchmarks/adapters/browse.mjs <config.json>
// browse (https://github.com/anomalyco/browse) drives a Chromium through its
// extension and a local relay. The adapter starts a relay with its own data
// folders, a headless Chromium with a new profile and the unpacked extension,
// pairs them as `browse install` does (the setup page with a one-time code),
// and then calls the browse CLI once per command, as an agent calls it.
// BROWSE names the CLI, BROWSE_CHROME (or CHROME) a Chromium that accepts
// --load-extension (Chromium or Chrome for Testing; branded Chrome refuses it)
// and BROWSE_EXTENSION the built extension folder (`bun run build` → dist/).
import { Buffer } from 'node:buffer'
import { spawn, spawnSync } from 'node:child_process'
import console from 'node:console'
import { createHash } from 'node:crypto'
import { mkdirSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs'
import { request } from 'node:http'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import process from 'node:process'

import * as z from 'zod'

import { ACTION_MS, message, now, play, readConfig, refs, sleep, thrice } from './common.mjs'

/** @typedef {import('../schema.mjs').BenchRun} BenchRun */
/** @typedef {import('../schema.mjs').BenchSite} BenchSite */

const config = readConfig()
const binary = process.env.BROWSE ?? 'browse'
const chrome =
  process.env.BROWSE_CHROME ??
  process.env.CHROME ??
  '/Applications/Chromium.app/Contents/MacOS/Chromium'
const extension = resolve(process.env.BROWSE_EXTENSION ?? 'browse-extension')
/**
 * Options for the snapshot an agent reads, as JSON. The default snapshot keeps
 * to <main> and stops after 80 lines, and its notes tell the agent how to see
 * more; BROWSE_SNAPSHOT='{"interactive":true,"within":"body","maxItems":200}'
 * reads every control on the page at once, as agent-browser's `snapshot -i` does.
 */
const snapshotOptions = z
  .record(z.string(), z.unknown())
  .parse(JSON.parse(process.env.BROWSE_SNAPSHOT ?? '{}'))
/** Extra Chromium switches, such as --no-sandbox in a container. */
const chromeArgs = (process.env.BROWSE_CHROME_ARGS ?? '').split(' ').filter(Boolean)

// Everything this run writes: the relay's token and pairings, and the profile.
const home = mkdtempSync(join(tmpdir(), 'suitecut-bench-browse-'))
const profile = join(home, 'profile')
mkdirSync(profile)
/**
 * Removes everything this run wrote.
 * @returns {void}
 */
const discard = () => {
  rmSync(home, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 })
}
/**
 * Runs a step that comes before the browser starts, so that a run which
 * cannot start (no built extension, no browse) leaves nothing behind.
 * @template T
 * @param {() => T} step Work that may throw.
 * @returns {T} Its result.
 */
const early = (step) => {
  try {
    return step()
  } catch (error) {
    discard()
    throw error
  }
}
const env = {
  ...process.env,
  XDG_CONFIG_HOME: join(home, 'config'),
  XDG_DATA_HOME: join(home, 'data'),
  XDG_STATE_HOME: join(home, 'state'),
  XDG_CACHE_HOME: join(home, 'cache'),
  // No self-update in the middle of a run.
  OPENCODE_BROWSER_AUTO_UPDATE: 'off',
  // browse paces its mouse and keys like a person by default. The other tools
  // send input at once, so the comparison turns that off; BROWSE_HUMAN_INPUT=1
  // measures the default.
  OPENCODE_BROWSER_HUMAN_INPUT: process.env.BROWSE_HUMAN_INPUT ?? '0',
}

/**
 * The id Chromium gives an unpacked extension with this manifest key: the
 * first 16 bytes of the key's SHA-256, written with the letters a to p.
 * @param {string} key Base64 of the public key the manifest carries.
 * @returns {string} Those 32 letters.
 */
const extensionId = (key) =>
  [...createHash('sha256').update(Buffer.from(key, 'base64')).digest('hex').slice(0, 32)]
    .map((digit) => String.fromCodePoint(97 + Number.parseInt(digit, 16)))
    .join('')
const id = early(() =>
  extensionId(
    z
      .object({ key: z.string() })
      .parse(JSON.parse(readFileSync(join(extension, 'manifest.json'), 'utf8'))).key,
  ),
)

/**
 * Runs one browse command.
 * @param {string} tool The command.
 * @param {...string} args Its arguments.
 * @returns {string} What it printed.
 */
function run(tool, ...args) {
  const child = spawnSync(binary, [tool, ...args], {
    encoding: 'utf8',
    env,
    timeout: 90000,
    maxBuffer: 1 << 28,
  })
  if (child.status !== 0)
    throw new Error(
      `browse ${tool}: ${String(child.status)} ${`${child.stderr}${child.stdout}`.slice(0, 300)}`,
    )
  return child.stdout
}
/**
 * Polls until `read` returns a value.
 * @template T
 * @param {string} what What is awaited, for the error.
 * @param {() => T | undefined | Promise<T | undefined>} read One look.
 * @param {number} [timeout] How long to keep looking.
 * @returns {Promise<T>} The value.
 */
async function until(what, read, timeout = 30000) {
  const deadline = now() + timeout
  while (now() < deadline) {
    try {
      const value = await read()
      if (value !== undefined) return value
    } catch {
      // Not there yet.
    }
    await sleep(50)
  }
  throw new Error(`browse: ${what} did not happen in ${String(timeout)} ms`)
}

/**
 * One request to Chromium's DevTools HTTP endpoint.
 * @param {number} port Its port.
 * @param {string} path The path and query.
 * @param {string} [method] GET, or PUT to open a tab.
 * @returns {Promise<string>} The response body.
 */
const devtools = (port, path, method = 'GET') =>
  new Promise((done, fail) => {
    request({ host: '127.0.0.1', port, path, method }, (response) => {
      let body = ''
      response.on('data', (chunk) => (body += String(chunk)))
      response.on('end', () => {
        done(body)
      })
    })
      .on('error', fail)
      .end()
  })

// Without the CLI there is no output to trim; the run then fails where it first needs browse.
const version = String(
  spawnSync(binary, ['version'], { encoding: 'utf8', env }).stdout ?? '',
).trim()
/** @type {BenchRun} */
const result = { tool: 'browse', version, sites: [], tasks: [] }
let start = now()
// The relay runs as this adapter's child, so its CPU and memory are counted.
const relay = spawn(binary, ['serve'], { env, stdio: 'ignore' })
// A program that cannot start is reported by the step that waits for it.
relay.on('error', () => undefined)
const browser = spawn(
  chrome,
  [
    '--headless=new',
    `--user-data-dir=${profile}`,
    `--load-extension=${extension}`,
    `--disable-extensions-except=${extension}`,
    // Only to open the setup page once the extension has loaded; browse itself
    // talks to the extension, not to this port.
    '--remote-debugging-port=0',
    '--window-size=1280,720',
    '--force-device-scale-factor=1',
    '--no-first-run',
    '--no-default-browser-check',
    ...chromeArgs,
    'about:blank',
  ],
  { stdio: 'ignore' },
)
browser.on('error', () => undefined)
const Targets = z.array(z.object({ type: z.string(), url: z.string() }))
const Status = z.object({
  relay: z.object({ endpoint: z.string() }),
  extension: z.object({ connected: z.boolean() }).optional(),
})
const Opened = z.object({ tab: z.union([z.number(), z.string()]) })
/**
 * The tab every command acts on, as `navigate` returned it: browse takes a
 * number for a tab it opened and a string only for a name the agent chose.
 * @type {number | string}
 */
let tab = ''
/**
 * Runs one browse tool on the tab.
 * @param {string} tool Which one, such as `snapshot`.
 * @param {Record<string, unknown>} [args] Its arguments.
 * @returns {string} What it printed.
 */
const call = (tool, args = {}) => run(tool, '--json', JSON.stringify({ tab, ...args }))
/**
 * Navigates and waits for the `load` event.
 * @param {string} url Where.
 * @returns {void}
 */
const goto = (url) => void call('navigate', { url })
/**
 * The page URL, or nothing while a navigation is replacing the document.
 * @returns {string} `location.href` of the tab.
 */
function readURL() {
  try {
    return z.string().parse(JSON.parse(call('eval', { expression: 'location.href' })))
  } catch {
    return ''
  }
}
try {
  const debugPort = await until('Chromium start', () => {
    const port = Number(readFileSync(join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0])
    return port > 0 ? port : undefined
  })
  await until('the extension load', async () => {
    const targets = Targets.parse(JSON.parse(await devtools(debugPort, '/json/list')))
    return targets.some((target) => target.url === `chrome-extension://${id}/background.js`)
      ? true
      : undefined
  })
  const relayPort = await until('the relay start', () => {
    const child = spawnSync(binary, ['status', '--json'], { encoding: 'utf8', env, timeout: 10000 })
    return Number(new URL(Status.parse(JSON.parse(child.stdout)).relay.endpoint).port) || undefined
  })
  // `browse pair` prints a one-time code and waits for the browser that
  // redeems it; the setup page redeems the code in its link.
  const pair = spawn(binary, ['pair', '--wait-seconds', '60'], {
    env,
    stdio: ['ignore', 'pipe', 'pipe'],
  })
  let printed = ''
  pair.stdout.on('data', (chunk) => (printed += String(chunk)))
  pair.stderr.on('data', (chunk) => (printed += String(chunk)))
  const paired = new Promise((done) => pair.on('close', done))
  const code = await until(
    'a pairing code',
    () => /\b[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}\b/u.exec(printed)?.[0],
  )
  const link = `chrome-extension://${id}/welcome.html#code=${code}&port=${String(relayPort)}`
  await devtools(debugPort, `/json/new?${encodeURIComponent(link)}`, 'PUT')
  if ((await paired) !== 0) throw new Error(`browse pair: ${printed.trim().slice(-300)}`)
  tab = Opened.parse(JSON.parse(run('navigate', 'about:blank'))).tab
  result.launchMs = now() - start
  call('emulate', { viewport: { width: 1280, height: 720, deviceScaleFactor: 1 } })
  for (const url of config.sites) {
    /** @type {BenchSite} */
    const site = { url, host: new URL(url).hostname }
    try {
      start = now()
      goto(url)
      site.loadMs = now() - start
      await sleep(1500)
      // What an agent reads by default: the compact outline, scoped to <main>
      // when the page has one and capped at 80 lines.
      const snapshot = await thrice(() => Promise.resolve(call('snapshot', snapshotOptions)))
      site.snapshot = { ms: snapshot.ms, all: snapshot.all, chars: snapshot.last.length }
      writeFileSync(`${config.out}-${site.host}.snapshot.txt`, snapshot.last)
      // The whole page: Playwright's ARIA tree in AI mode.
      const whole = await thrice(() => Promise.resolve(call('snapshot', { mode: 'aria' })))
      site.snapshotFull = { ms: whole.ms, all: whole.all, chars: whole.last.length }
      writeFileSync(`${config.out}-${site.host}.snapshotFull.txt`, whole.last)
      const file = `${config.out}-${site.host}.png`
      const shot = await thrice(() => {
        run('screenshot', '--tab', String(tab), '--output', file)
        const bytes = statSync(file).size
        rmSync(file)
        return Promise.resolve(bytes)
      })
      site.screenshot = { ms: shot.ms, all: shot.all, bytes: shot.last }
    } catch (error) {
      site.error = message(error)
    }
    result.sites.push(site)
  }
  for (const task of config.tasks)
    result.tasks.push(
      await play(task, {
        goto: (url) => Promise.resolve(goto(url)),
        snapshot: () => Promise.resolve(call('snapshot', snapshotOptions)),
        candidates: refs,
        click: (ref) => Promise.resolve(void call('click', { ref, timeout: ACTION_MS })),
        fill: (ref, text) =>
          Promise.resolve(void call('fill', { ref, value: text, timeout: ACTION_MS })),
        press: (key) => Promise.resolve(void call('press', { key, timeout: ACTION_MS })),
        url: () => Promise.resolve(readURL()),
      }),
    )
} catch (error) {
  result.error = message(error)
} finally {
  start = now()
  const closed = Promise.all(
    [browser, relay].map((child) =>
      child.exitCode === null ? new Promise((done) => child.on('close', done)) : Promise.resolve(),
    ),
  )
  browser.kill('SIGTERM')
  relay.kill('SIGTERM')
  await Promise.race([closed, sleep(10000)])
  browser.kill('SIGKILL')
  relay.kill('SIGKILL')
  result.closeMs = now() - start
  discard()
}
console.log(JSON.stringify(result))
