// SPDX-License-Identifier: MIT
// Suitecut through suitecut-native-control in its JSON-lines mode: one control process owns
// one engine, and each call is one request line and one reply line, as an agent holding its
// MCP connection works. SUITECUT_CONTROL names the CLI and SUITECUT_BROWSER the engine.
// SUITECUT_TOOLS sets the tool groups (default `core`, what the CLI and MCP give an agent).
import { Buffer } from 'node:buffer'
import { spawn } from 'node:child_process'
import process from 'node:process'
import { createInterface } from 'node:readline'

import * as z from 'zod'

import { now, outline, sleep } from './common.mjs'

/** @typedef {import('./common.mjs').Driver} Driver */

/** How long an answer looks for the dialog, which may open a moment after the click returns. */
const DIALOG_MS = 500

const Reply = z.object({
  ok: z.boolean(),
  error: z.object({ message: z.string() }).partial().optional(),
  result: z.json().optional(),
})
const Outcome = z.object({
  ok: z.boolean().optional(),
  error: z.object({ message: z.string() }).partial().optional(),
})
const Outline = z.object({ outline: z.string() })
const Dialogs = z.object({ dialogs: z.object({ dialogs: z.array(z.json()) }) })
const Pages = z.object({ pages: z.array(z.object({ pageId: z.number() })) })

/**
 * A Suitecut driver.
 * @returns {Driver} The driver.
 */
export default function suitecut() {
  const control = process.env.SUITECUT_CONTROL ?? ''
  const engine = process.env.SUITECUT_BROWSER ?? ''
  const groups = process.env.SUITECUT_TOOLS ?? 'core'
  /** @type {import('node:child_process').ChildProcessWithoutNullStreams | undefined} */
  let child
  /** @type {((line: string | Error) => void)[]} */
  const waiting = []
  let stderr = ''

  /**
   * Sends one request and reads its reply.
   * @param {string} tool The agent tool.
   * @param {Record<string, z.infer<ReturnType<typeof z.json>>>} args Its arguments.
   * @returns {Promise<z.infer<ReturnType<typeof z.json>>>} The reply's result.
   */
  const call = async (tool, args = {}) => {
    const running = child
    if (!running) throw new Error('suitecut is not running')
    /** @type {string} */
    const line = await new Promise((done, fail) => {
      waiting.push((reply) => {
        if (reply instanceof Error) fail(reply)
        else done(reply)
      })
      running.stdin.write(`${JSON.stringify({ tool, arguments: args })}\n`)
    })
    const reply = Reply.parse(JSON.parse(line))
    if (!reply.ok) throw new Error(`suitecut ${tool}: ${reply.error?.message ?? 'failed'}`)
    const outcome = Outcome.safeParse(reply.result).data
    if (outcome?.ok === false)
      throw new Error(`suitecut ${tool}: ${outcome.error?.message ?? 'failed'}`)
    return reply.result ?? null
  }
  /**
   * One input action, without the observation `act` would otherwise return.
   * @param {Record<string, z.infer<ReturnType<typeof z.json>>>} args The action.
   * @returns {Promise<void>} Once the engine acknowledged it.
   */
  const act = async (args) => void (await call('act', { ...args, response: 'none' }))
  // `observe` with no options is what the agent skill shipped with the CLI tells an agent to
  // read: the page as an outline, with its text. The skill offers `interactive` (controls
  // only) as a way to read less; a driver takes the default.
  const observe = async () => Outline.parse(await call('observe', {})).outline

  return {
    name: 'suitecut',
    surface: `suitecut-native-control, JSON lines, --tools ${groups}`,
    launch: async () => {
      if (!control || !engine) throw new Error('Set SUITECUT_CONTROL and SUITECUT_BROWSER')
      const started = spawn(control, ['--backend', 'cef', '--browser', engine, '--tools', groups], {
        stdio: ['pipe', 'pipe', 'pipe'],
      })
      child = started
      started.stderr.on('data', (chunk) => (stderr = `${stderr}${String(chunk)}`.slice(-2000)))
      started.stdin.on('error', () => undefined)
      createInterface({ input: started.stdout, crlfDelay: Infinity }).on('line', (line) => {
        // Each request gets exactly one reply line: a JSON object with a boolean `ok`.
        if (line.startsWith('{') && /"ok":(?:true|false)/u.test(line)) waiting.shift()?.(line)
      })
      started.on('close', (code) => {
        const gone = new Error(`suitecut-native-control exited (${String(code)}): ${stderr.trim()}`)
        for (const reply of waiting.splice(0)) reply(gone)
        child = undefined
      })
      await call('get', { kind: 'url' })
      const version = spawn(control, ['--version'], { stdio: ['ignore', 'pipe', 'ignore'] })
      let text = ''
      for await (const chunk of version.stdout) text += String(chunk)
      return text.trim()
    },
    goto: async (url) => act({ action: 'navigate', url, timeoutMs: 30000 }),
    snapshot: () => observe(),
    controls: (snapshot) => outline(snapshot),
    click: (ref) => act({ action: 'click', ref }),
    dblclick: (ref) => act({ action: 'doubleclick', ref }),
    fill: (ref, text) => act({ action: 'fill', ref, value: text }),
    select: (ref, option) => act({ action: 'select', ref, values: [option] }),
    hover: (ref) => act({ action: 'hover', ref }),
    press: (key) => act({ action: 'press', key }),
    upload: async (ref, path) => void (await call('upload', { ref, files: [path] })),
    drag: (from, to) => act({ action: 'drag', source: from, target: to }),
    // `click` returns as soon as the click is delivered; the page may open its dialog a
    // moment later. The engine holds every dialog until it is answered.
    afterDialog: async (answer) => {
      const deadline = now() + DIALOG_MS
      while (
        Dialogs.parse(await call('observe', { mode: 'dialogs' })).dialogs.dialogs.length === 0
      ) {
        if (now() > deadline) return
        await sleep(50)
      }
      await act({
        action: 'dialog',
        accept: answer.accept,
        ...(answer.text === undefined ? {} : { promptText: answer.text }),
      })
    },
    newestTab: async () => {
      const { pages } = Pages.parse(await call('pages', { action: 'list' }))
      const newest = Math.max(...pages.map((page) => page.pageId))
      await call('pages', { action: 'switch', pageId: newest })
    },
    openTab: async (url) => void (await call('pages', { action: 'new', url })),
    back: async () => void (await call('history', { action: 'back' })),
    screenshot: async () => {
      const image = z
        .object({ base64: z.string() })
        .parse(await call('observe', { mode: 'screenshot' }))
      return Buffer.from(image.base64, 'base64').length
    },
    close: async () => {
      const running = child
      if (!running) return
      const exited = new Promise((done) => running.once('close', done))
      // End of input closes the engine and its profile, then the CLI exits.
      running.stdin.end()
      await exited
    },
  }
}
