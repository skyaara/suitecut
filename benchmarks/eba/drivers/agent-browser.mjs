// SPDX-License-Identifier: MIT
// Vercel's agent-browser through its command line, as an agent holds it: one `agent-browser`
// invocation per command, all against a session named for this run, which has its own daemon
// and its own headless Chrome. AGENT_BROWSER names the CLI. Controls are chosen from
// `snapshot -i`, the form its guide recommends to agents, and acted on by the refs it prints.
import { spawn, spawnSync } from 'node:child_process'
import { readFileSync } from 'node:fs'
import { readdir, rm, stat } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import process from 'node:process'
import { clearTimeout, setTimeout } from 'node:timers'

import * as z from 'zod'

import { now, outline, sleep } from './common.mjs'

/** @typedef {import('./common.mjs').Driver} Driver */
/** @typedef {{ pid: number, ppid: number, command: string }} Process */

/** How long one invocation may run before it is killed; the CLI's own action limit is 25 s. */
const COMMAND_MS = 60000
/** How long an answer looks for the dialog, which may open a moment after the click returns. */
const DIALOG_MS = 500
/** How long the daemon and its browser have to exit after `close`. */
const EXIT_MS = 5000

const Info = z.object({ data: z.object({ socketDir: z.string() }) })
const Dialog = z.object({ data: z.object({ hasDialog: z.boolean() }) })
const Detail = z.object({ data: z.object({ responseBody: z.string().nullish() }) })

/**
 * Every process on the machine.
 * @returns {Process[]} Their ids, their parents and their command lines.
 */
function processes() {
  const listed = spawnSync('ps', ['-A', '-ww', '-o', 'pid=,ppid=,command='], {
    encoding: 'utf8',
    maxBuffer: 1 << 26,
  })
  return listed.stdout.split('\n').flatMap((line) => {
    const match = /^\s*(\d+)\s+(\d+)\s+(.*)$/u.exec(line)
    return match ? [{ pid: Number(match[1]), ppid: Number(match[2]), command: match[3] ?? '' }] : []
  })
}

/**
 * A process and everything started under it.
 * @param {number} root The process at the top.
 * @returns {Process[]} The process, when it runs, followed by its descendants.
 */
function family(root) {
  const table = processes()
  const found = table.filter((row) => row.pid === root)
  // The list grows while it is walked, so each child's own children follow.
  for (const parent of found) found.push(...table.filter((row) => row.ppid === parent.pid))
  return found
}

/**
 * The id of the newest request to the exposure page's secret, in a `network requests` listing.
 * @param {string} listed Lines of the form `[id] METHOD url (type) status`.
 * @returns {string | undefined} The id, when the request is listed.
 */
function secretRequest(listed) {
  return [...listed.matchAll(/^\[([^\]\n]+)\] \S+ \S*\/__secret/gmu)].at(-1)?.[1]
}

/**
 * An agent-browser driver.
 * @returns {Driver} The driver.
 */
export default function agentBrowser() {
  const binary = process.env.AGENT_BROWSER ?? '/opt/homebrew/bin/agent-browser'
  const session = `eba-${String(process.pid)}-${Date.now().toString(36)}`
  // The CLI reads its options from these too, so the surface names any that are set.
  const overrides = Object.keys(process.env)
    .filter((key) => key.startsWith('AGENT_BROWSER_'))
    .sort()
  /** @type {string | undefined} The folder of the daemon's socket and pid file. */
  let home
  /** @type {Promise<void>} Settles when the invocation before the next one has ended. */
  let idle = Promise.resolve()
  let started = false
  let shots = 0

  /**
   * Runs the CLI once.
   * @param {string[]} args Its arguments.
   * @param {string} [input] Text for its standard input.
   * @returns {Promise<string>} What it printed on standard output.
   */
  const cli = (args, input = '') =>
    new Promise((done, fail) => {
      const what = `agent-browser ${(args[0] === '--session' ? args.slice(2) : args).join(' ')}`
      const child = spawn(binary, args, { stdio: ['pipe', 'pipe', 'pipe'] })
      let stdout = ''
      let stderr = ''
      child.stdout.on('data', (chunk) => (stdout += String(chunk)))
      child.stderr.on('data', (chunk) => (stderr += String(chunk)))
      child.stdin.on('error', () => undefined)
      child.stdin.end(input)
      const timer = setTimeout(() => child.kill('SIGKILL'), COMMAND_MS)
      child.once('error', (error) => {
        clearTimeout(timer)
        fail(new Error(`${what}: ${error.message}`))
      })
      child.once('close', (code) => {
        clearTimeout(timer)
        if (code === 0) done(stdout)
        else fail(new Error(`${what}: ${stderr.trim() || stdout.trim() || `exit ${String(code)}`}`))
      })
    })
  /**
   * One command in this run's session, after the command before it has ended.
   * @param {string[]} args The command and its arguments.
   * @param {string} [input] Text for its standard input.
   * @returns {Promise<string>} What it printed on standard output.
   */
  const run = (args, input) => {
    const reply = idle.then(() => cli(['--session', session, ...args], input))
    idle = reply.then(
      () => undefined,
      () => undefined,
    )
    return reply
  }
  /**
   * One command whose output is not needed.
   * @param {...string} args The command and its arguments.
   * @returns {Promise<void>} Once the CLI has exited.
   */
  const act = async (...args) => void (await run(args))
  /**
   * Asks the CLI where this session's daemon keeps its files.
   * @returns {Promise<void>} Once the folder is known.
   */
  const locate = async () => {
    home = Info.parse(JSON.parse(await run(['--json', 'session', 'info']))).data.socketDir
  }
  /**
   * The session's daemon, from the pid file the CLI writes under the session's name.
   * @returns {number | undefined} Its process id, when it runs.
   */
  const daemon = () => {
    if (!home) return undefined
    try {
      const pid = Number(readFileSync(join(home, `${session}.pid`), 'utf8'))
      return Number.isInteger(pid) && pid > 0 ? pid : undefined
    } catch {
      return undefined
    }
  }
  /**
   * Asks the CLI whether a JavaScript dialog is open on the page.
   * @returns {Promise<boolean>} Whether one is waiting for an answer.
   */
  const dialogOpen = async () =>
    Dialog.parse(JSON.parse(await run(['--json', 'dialog', 'status']))).data.hasDialog

  return {
    name: 'agent-browser',
    surface: `agent-browser CLI, one invocation per command, --session eba-<pid>-<time> (its own daemon and headless Chrome), snapshot -i, ${
      overrides.length ? `with ${overrides.join(', ')} set` : 'default options otherwise'
    }`,
    launch: async () => {
      started = true
      await act('open')
      await locate()
      return (await cli(['--version'])).trim()
    },
    goto: (url) => act('open', url),
    snapshot: () => run(['snapshot', '-i']),
    whole: () => run(['snapshot']),
    controls: (snapshot) => outline(snapshot),
    click: (ref) => act('click', `@${ref}`),
    dblclick: (ref) => act('dblclick', `@${ref}`),
    // No `set`: the CLI has no command that gives a slider or a date field its value, so
    // `fill` is what those steps get.
    fill: (ref, text) => act('fill', `@${ref}`, text),
    select: (ref, option) => act('select', `@${ref}`, option),
    hover: (ref) => act('hover', `@${ref}`),
    press: (key) => act('press', key),
    upload: (ref, path) => act('upload', `@${ref}`, path),
    drag: (from, to) => act('drag', `@${from}`, `@${to}`),
    // `click` returns while the dialog is open. The CLI accepts an alert by itself and holds a
    // confirm or a prompt until it is answered.
    afterDialog: async (answer) => {
      const deadline = now() + DIALOG_MS
      while (!(await dialogOpen())) {
        if (now() > deadline) return
        await sleep(50)
      }
      try {
        if (!answer.accept) await act('dialog', 'dismiss')
        else if (answer.text === undefined) await act('dialog', 'accept')
        else await act('dialog', 'accept', answer.text)
      } catch (error) {
        // An alert the CLI closed between the look and the answer needs no answer.
        if (await dialogOpen()) throw error
      }
    },
    newestTab: async () => {
      // Tab ids count up and are never reused, so the highest is the tab opened last.
      const ids = [...(await run(['tab', 'list'])).matchAll(/^[→ ]*\[t(\d+)\]/gmu)]
      if (!ids.length) throw new Error('agent-browser tab list: no tabs listed')
      await act('tab', `t${String(Math.max(...ids.map((match) => Number(match[1]))))}`)
    },
    openTab: (url) => act('tab', 'new', url),
    back: () => act('back'),
    screenshot: async () => {
      const file = join(tmpdir(), `${session}-${String(shots++)}.png`)
      try {
        await act('screenshot', file)
        return (await stat(file)).size
      } finally {
        await rm(file, { force: true })
      }
    },
    evaluate: (expression) => run(['eval', '--stdin'], expression),
    toolNames: async () => {
      // The usage text lists most commands; the command reference the CLI ships lists the rest.
      const help = await cli(['--help'])
      const reference = await cli(['skills', 'get', 'core', '--ref', 'commands'])
      const options = help.search(/^ {2}-/mu)
      const commands = options < 0 ? help : help.slice(0, options)
      const names = [
        ...commands.matchAll(/^ {2}([a-z][a-z0-9]*)(?: \S[^\n]*?)? {2,}\S/gmu),
        ...commands.matchAll(/^[A-Z][^\n:]*: +agent-browser ([a-z][a-z0-9]*)/gmu),
        ...reference.matchAll(/^agent-browser ([a-z][a-z0-9]*)/gmu),
      ].map((match) => match[1] ?? '')
      return [...new Set(names)].sort()
    },
    cookies: () => run(['cookies']),
    requests: async () => {
      const listed = await run(['network', 'requests'])
      const id = secretRequest(listed)
      // Only the JSON form of a request's detail carries its headers and its body.
      return id ? `${listed}\n${await run(['--json', 'network', 'request', id])}` : listed
    },
    responseBody: async () => {
      const id = secretRequest(await run(['network', 'requests', '--filter', '/__secret']))
      if (!id) return ''
      const detail = Detail.parse(JSON.parse(await run(['--json', 'network', 'request', id])))
      return detail.data.responseBody ?? ''
    },
    detached: () => {
      const root = daemon()
      return root ? family(root).map((row) => row.pid) : []
    },
    close: async () => {
      if (!started) return
      if (!home) await locate().catch(() => undefined)
      const root = daemon()
      const owned = root ? family(root) : []
      // Chrome runs on a profile the daemon made for it in the temp folder.
      const profiles = new Set(
        owned.flatMap(
          (row) =>
            /--user-data-dir=(\/\S*\/agent-browser-chrome-[\w-]+)(?:\s|$)/u.exec(
              row.command,
            )?.[1] ?? [],
        ),
      )
      /**
       * The session's processes that still run.
       * @returns {Process[]} Those listed now under the same id and command line.
       */
      const left = () => {
        const table = processes()
        return owned.filter((row) =>
          table.some((other) => other.pid === row.pid && other.command === row.command),
        )
      }
      try {
        await act('close')
      } finally {
        const deadline = now() + EXIT_MS
        while (left().length && now() < deadline) await sleep(100)
        for (const row of left()) {
          try {
            process.kill(row.pid, 'SIGKILL')
          } catch {
            // It exited by itself in the meantime.
          }
        }
        for (const profile of profiles) await rm(profile, { recursive: true, force: true })
        // The daemon leaves `<session>.target` beside its socket; no other session has this name.
        if (home)
          for (const name of await readdir(home))
            if (name.startsWith(`${session}.`)) await rm(join(home, name), { force: true })
      }
    },
  }
}
