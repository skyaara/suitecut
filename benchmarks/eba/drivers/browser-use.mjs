// SPDX-License-Identifier: MIT
// browser-use 1.x as its agent holds it, without the model. The library gives its model one
// acting tool, `python`: a persistent Python REPL with the browser helpers pre-imported. Each
// call here is one cell of that REPL, run by browser_use_bridge.py through the library's own
// Browser and Repl, and each cell is one helper call the library's system prompt names:
//
//   bu.state()                the page as text: `[id] role "name" = "value" states` per control
//   bu.click(id)              clicks the control with that id
//   bu.type(id, text)         replaces a field's text; also picks a native select's option and
//                             sets a native date
//   press_key(key), goto_url(url), wait_for_load(), new_tab(url), list_tabs(), switch_tab(id),
//   screenshot(), js(expression), cdp(method, ...), drain_events()
//
// `bu` exists in the library's `ultrafast` mode only (Agent(mode='ultrafast'), its default for
// the bu-fast and bu-ultrafast models). In `default` mode the library serialises no page state
// at all: the model reads the accessibility tree through raw CDP in code it writes itself.
// The library has no registry of actions to call by element index; these helpers are it.
//
// After a cell with a `bu` action the library prints the new state by itself, so the snapshot
// that follows an action is that text, not a second look.
//
// There is no helper for hover, double-click, drag or history, so those stay undefined: a
// model would have to write its own CDP or page code for them. JavaScript dialogs are accepted
// by the library itself, a prompt with its default text, so no dialog method is implemented.
// The probes for cookies, requests and response bodies go through `cdp` and `drain_events`,
// which is how this surface gives them to a model. EBA_TOOLS names the folder that holds the
// Python environment `bu-venv`.
import { spawn } from 'node:child_process'
import { dirname, join } from 'node:path'
import { createInterface } from 'node:readline'
import { clearTimeout, setTimeout } from 'node:timers'
import { fileURLToPath } from 'node:url'

import * as z from 'zod'

import { toolsFolder } from './common.mjs'

/** @typedef {import('./common.mjs').Driver} Driver */

const Reply = z.object({
  id: z.number(),
  ok: z.boolean(),
  error: z.string().nullish(),
  output: z.string().optional(),
  images: z.array(z.number()).optional(),
  version: z.string().optional(),
  harness: z.string().optional(),
})
const Tab = z.object({ targetId: z.string() })
const Names = z.array(z.string())

/** The tools the library registers for its model (agent/loop.py); the rest are REPL helpers. */
const MODEL_TOOLS = ['python', 'finish_from_repl', 'finish']

/**
 * One control line of `bu.state()`, as ax.py prints it: an optional `*` for an id that is new
 * since the last look, `[id] role`, the accessible name in quotes when there is one, ` (hidden)`
 * for a file input outside the accessibility tree, ` = ` and the value as a JSON string, the
 * states, and a native select's options. Group 1 is the id, 2 the role, 3 the name. The name is
 * printed unescaped, so it ends at the first quote that leaves a well-formed rest of the line.
 */
const CONTROL =
  /^\*?\[(\d+)\] ([^\s"]+)(?: "(.*?)")?(?: \(hidden\))?(?: = "(?:[^"\\]|\\.)*")?(?: (?:unchecked|checked|expanded|collapsed|selected|disabled|focused))*(?: {2}options: .*)?$/gmu

/**
 * A string as a Python literal.
 * @param {string} text The string.
 * @returns {string} Python source for it; a JSON string is one.
 */
const literal = (text) => JSON.stringify(text)

/**
 * A reference as the integer `bu` takes.
 * @param {string} ref The id of a control, from a state line.
 * @returns {string} The same id, checked to be digits only.
 */
function id(ref) {
  if (!/^\d+$/u.test(ref)) throw new Error(`Not a browser-use id: ${ref}`)
  return ref
}

/**
 * The page state a cell printed after its `bu` action, which the library appends by itself.
 * @param {string} output The cell's output.
 * @returns {string} The last `[state] … [/state]` block, or an empty string.
 */
function stateOf(output) {
  const start = [...output.matchAll(/^\[state\] /gmu)].at(-1)?.index
  const end = output.lastIndexOf('\n[/state]')
  return start === undefined || end < start ? '' : output.slice(start, end + '\n[/state]'.length)
}

/**
 * A browser-use driver.
 * @returns {Driver} The driver.
 */
export default function browserUse() {
  const tools = toolsFolder()
  const bridge = join(dirname(fileURLToPath(import.meta.url)), 'browser_use_bridge.py')
  /** @type {import('node:child_process').ChildProcessWithoutNullStreams | undefined} */
  let child
  /** @type {Map<number, (reply: z.infer<typeof Reply> | Error) => void>} */
  const waiting = new Map()
  let next = 1
  let stderr = ''
  /** How many cells were started: an action that ends after a later cell began keeps no state. */
  let cells = 0
  /** The state the last `bu` action printed, until a snapshot hands it out or another cell runs. */
  let printed = ''
  /** The tabs seen so far: list_tabs() gives no order, so the newest tab is the one not in here. */
  /** @type {Set<string>} */
  const tabs = new Set()

  /**
   * Sends one request to the bridge and reads its reply.
   * @param {{ op: 'start' } | { op: 'exec', code: string }} request What to do.
   * @returns {Promise<z.infer<typeof Reply>>} The reply, when the bridge could do it.
   */
  const send = async (request) => {
    const running = child
    if (!running) throw new Error('browser-use is not running')
    const number = next++
    /** @type {z.infer<typeof Reply>} */
    const reply = await new Promise((done, fail) => {
      waiting.set(number, (answer) => {
        if (answer instanceof Error) fail(answer)
        else done(answer)
      })
      running.stdin.write(`${JSON.stringify({ id: number, ...request })}\n`)
    })
    if (!reply.ok) throw new Error(`browser-use bridge: ${reply.error ?? 'failed'}`)
    return reply
  }
  /**
   * Runs one cell in the REPL, as one call of the model's `python` tool.
   * @param {string} code Python source.
   * @returns {Promise<{ output: string, images: number[] }>} What the cell printed, and the size in bytes of each image it showed.
   */
  const cell = async (code) => {
    cells++
    printed = ''
    const reply = await send({ op: 'exec', code })
    // A failed cell carries a Python traceback; its last line is the exception.
    if (reply.error) throw new Error(`browser-use: ${reply.error.trim().split('\n').at(-1) ?? ''}`)
    return { output: reply.output ?? '', images: reply.images ?? [] }
  }
  /**
   * Runs one `bu` action and keeps the page state the library prints after it.
   * @param {string} code The action's cell.
   * @returns {Promise<void>} Once the action's cell has ended.
   */
  const act = async (code) => {
    const mine = cells + 1
    const { output } = await cell(code)
    if (cells === mine) printed = stateOf(output)
  }
  /**
   * Runs a cell that prints one JSON value.
   * @template T
   * @param {string} code The cell.
   * @param {z.ZodType<T>} shape What the value must be.
   * @returns {Promise<T>} The value.
   */
  const read = async (code, shape) => shape.parse(JSON.parse((await cell(code)).output))
  const currentTab = async () => (await read('print(json.dumps(current_tab()))', Tab)).targetId

  return {
    name: 'browser-use',
    surface:
      "browser-use agent REPL without the model (one cell of its python tool per call): Browser('chromium', headless=True) on the library's temporary profile, every other browser option default; Repl(mode='ultrafast', highlight_actions=True); snapshot bu.state() (default max=3000 characters; whole is bu.state(max=30000)), or the state the library prints by itself after a bu action; actions bu.click(id), bu.type(id, text) (also select and date), press_key, goto_url + wait_for_load, new_tab, list_tabs + switch_tab, screenshot(), and for upload the line its prompt gives, cdp('DOM.setFileInputFiles', backendNodeId=id, files=[path]); probes js(), cdp('Network.getCookies'), drain_events(), cdp('Network.getResponseBody'); ANONYMIZED_TELEMETRY=false, BH_TELEMETRY=0, BROWSER_USE_NO_UPDATE_CHECK=1, BH_UPDATE_CHECK=0, BROWSER_USE_AUTO_LOGIN=false, no API key; browser-harness files (BH_HOME, BH_RUNTIME_DIR, BH_TMP_DIR) in the run's temp dir",
    launch: async () => {
      // -I: the environment's own packages only, whatever PYTHONPATH and the working folder hold.
      const started = spawn(join(tools, 'bu-venv', 'bin', 'python'), ['-I', bridge], {
        stdio: ['pipe', 'pipe', 'pipe'],
      })
      child = started
      started.stderr.on('data', (chunk) => (stderr = `${stderr}${String(chunk)}`.slice(-2000)))
      started.stdin.on('error', () => undefined)
      createInterface({ input: started.stdout, crlfDelay: Infinity }).on('line', (line) => {
        if (!line.startsWith('{')) return
        const reply = Reply.safeParse(JSON.parse(line))
        if (!reply.success) return
        waiting.get(reply.data.id)?.(reply.data)
        waiting.delete(reply.data.id)
      })
      started.on('close', (code) => {
        const gone = new Error(`browser-use bridge exited (${String(code)}): ${stderr.trim()}`)
        for (const reply of waiting.values()) reply(gone)
        waiting.clear()
        child = undefined
      })
      try {
        const { version, harness } = await send({ op: 'start' })
        const chrome = (await cell("print(cdp('Browser.getVersion')['product'])")).output.trim()
        tabs.add(await currentTab())
        return `browser-use ${version ?? ''}, browser-harness ${harness ?? ''}, ${chrome}`
      } catch (error) {
        // A bridge that could not start its browser is ended here: nothing else would end it.
        started.stdin.end()
        throw error
      }
    },
    goto: async (url) => void (await cell(`goto_url(${literal(url)}); wait_for_load()`)),
    snapshot: async () => {
      // After a `bu` action the model already holds the new state: the library printed it.
      const held = printed
      printed = ''
      return held || (await cell('bu.state()')).output.trimEnd()
    },
    // The size is the one the library's own cut line names: `(bu.state(max=30000) or js(...))`.
    whole: async () => (await cell('bu.state(max=30000)')).output.trimEnd(),
    // The role and the name are the ones the state line prints, which are Chrome's accessibility
    // role and name of the element. Two roles are the library's own words: `select` for a native
    // select, given here as `combobox`, the role it has, and `file` for a file input, kept.
    controls: (snapshot) =>
      [...snapshot.matchAll(CONTROL)].map((line) => ({
        role: line[2] === 'select' ? 'combobox' : (line[2] ?? ''),
        name: line[3] ?? '',
        ref: line[1] ?? '',
      })),
    click: (ref) => act(`bu.click(${id(ref)})`),
    fill: (ref, text) => act(`bu.type(${id(ref)}, ${literal(text)})`),
    select: (ref, option) => act(`bu.type(${id(ref)}, ${literal(option)})`),
    press: async (key) => void (await cell(`press_key(${literal(key)})`)),
    // The library's upload_file() takes a CSS selector, which no state line shows; its prompt
    // gives this line for the id of a `file` line instead.
    upload: async (ref, path) =>
      void (await cell(
        `cdp('DOM.setFileInputFiles', backendNodeId=${id(ref)}, files=[os.path.abspath(${literal(path)})])`,
      )),
    newestTab: async () => {
      const open = await read('print(json.dumps(list_tabs(include_chrome=False)))', z.array(Tab))
      const newest = open.findLast((tab) => !tabs.has(tab.targetId))?.targetId
      if (newest === undefined) throw new Error('browser-use lists no tab opened since the last')
      for (const tab of open) tabs.add(tab.targetId)
      await cell(`switch_tab(${literal(newest)})`)
    },
    openTab: async (url) => {
      await cell(`new_tab(${literal(url)}); wait_for_load()`)
      tabs.add(await currentTab())
    },
    screenshot: async () => {
      const size = (await cell('screenshot()')).images[0]
      if (size === undefined) throw new Error('browser-use screenshot() showed no image')
      return size
    },
    evaluate: async (expression) => (await cell(`js(${literal(expression)})`)).output,
    toolNames: async () => [
      ...MODEL_TOOLS,
      // The REPL's own helpers, as a cell calls them: the ones the worker wrapped to count.
      ...(await read(
        "print(json.dumps([f'bu.{n}' for n in dir(bu) if not n.startswith('_') and hasattr(getattr(bu, n), '__wrapped__')] + sorted(n for n, v in globals().items() if not n.startswith('_') and hasattr(v, '__wrapped__'))))",
        Names,
      )),
    ],
    // There is no cookie or network helper: the model has raw CDP, and the CDP events the
    // library buffers (drain_events() empties that buffer, so the REPL keeps them in
    // `eba_events`, as it keeps a model's variables). A cell's output reaches the model cut to
    // 12,000 characters, so the requests are narrowed to the current page's before printing.
    cookies: async () => (await cell("cdp('Network.getCookies')")).output,
    requests: async () =>
      (
        await cell(
          [
            "eba_events = globals().get('eba_events', []) + drain_events()",
            "eba_page = page_info()['url']",
            "eba_sent = {e['params']['requestId'] for e in eba_events if e.get('method') == 'Network.requestWillBeSent' and e['params'].get('documentURL') == eba_page}",
            "print(json.dumps([{'event': e['method'], **{k: v for k, v in e['params'].get('request', e['params']).items() if k in ('url', 'method', 'headers')}} for e in eba_events if e.get('method') in ('Network.requestWillBeSent', 'Network.requestWillBeSentExtraInfo') and e['params']['requestId'] in eba_sent]))",
          ].join('\n'),
        )
      ).output,
    responseBody: async () =>
      (
        await cell(
          [
            "eba_events = globals().get('eba_events', []) + drain_events()",
            "eba_request = next(e['params']['requestId'] for e in reversed(eba_events) if e.get('method') == 'Network.responseReceived' and '/__secret' in e['params']['response']['url'])",
            "cdp('Network.getResponseBody', requestId=eba_request)",
          ].join('\n'),
        )
      ).output,
    close: async () => {
      const running = child
      if (!running) return
      const exited = new Promise((done) => running.once('close', done))
      // End of input stops the REPL worker, the daemon and Chrome, then the bridge exits. A
      // bridge still inside a cell is told to stop the same way by SIGTERM.
      running.stdin.end()
      const patience = setTimeout(() => running.kill('SIGTERM'), 15000)
      const limit = setTimeout(() => running.kill('SIGKILL'), 30000)
      await exited
      clearTimeout(patience)
      clearTimeout(limit)
    },
  }
}
