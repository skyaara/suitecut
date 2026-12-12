// SPDX-License-Identifier: MIT
// What every driver implements, and how a task is played through one.
//
// A driver is the tool as an agent holds it: it reads the tool's own snapshot text and acts
// through the tool's own actions, by the references that snapshot gives. Nothing here reaches
// into the page behind the tool's back; a tool that cannot do a step fails the step.
import { homedir } from 'node:os'
import { performance } from 'node:perf_hooks'
import process from 'node:process'
import { setTimeout as delay } from 'node:timers/promises'
import { fileURLToPath } from 'node:url'

/** @typedef {import('../tasks.mjs').EbaTask} EbaTask */
/** @typedef {import('../tasks.mjs').EbaStep} EbaStep */
/** @typedef {import('../server.mjs').Fixture} Fixture */
/** @typedef {{ role: string, name: string, ref: string }} Control */
/** @typedef {{ accept: boolean, text?: string | undefined }} DialogAnswer */

/**
 * @typedef {object} Driver
 * @property {string} name The tool's name in results.
 * @property {string} surface Which of the tool's interfaces is driven, and with which options.
 * @property {() => Promise<string>} launch Starts the tool and its browser; resolves to the tool's version.
 * @property {(url: string) => Promise<void>} goto Loads a page.
 * @property {() => Promise<string>} snapshot The text the tool gives an agent to choose a control.
 * @property {(() => Promise<string>) | undefined} [whole] The tool's fullest page text, when it has a second form.
 * @property {(snapshot: string) => Control[]} controls The controls a snapshot lists, with their references.
 * @property {(ref: string) => Promise<void>} click Clicks a control.
 * @property {(ref: string, text: string) => Promise<void>} fill Replaces a text field's content.
 * @property {(key: string) => Promise<void>} press Presses a key on the page.
 * @property {((ref: string) => Promise<void>) | undefined} [dblclick] Double-clicks a control.
 * @property {((ref: string, value: string) => Promise<void>) | undefined} [set] Sets a slider or a date; `fill` is used when absent.
 * @property {((ref: string, option: string) => Promise<void>) | undefined} [select] Chooses an option of a native select by its label.
 * @property {((ref: string) => Promise<void>) | undefined} [hover] Moves the pointer over a control.
 * @property {((ref: string, path: string) => Promise<void>) | undefined} [upload] Gives a file field a local file.
 * @property {((from: string, to: string) => Promise<void>) | undefined} [drag] Drags one control onto another.
 * @property {((answer: DialogAnswer) => Promise<void>) | undefined} [beforeDialog] Says how to answer the next dialog, for tools that are told in advance.
 * @property {((answer: DialogAnswer) => Promise<void>) | undefined} [afterDialog] Answers the open dialog, for tools that hold it.
 * @property {(() => Promise<void>) | undefined} [newestTab] Moves to the most recently opened tab.
 * @property {(() => Promise<void>) | undefined} [back] Goes back in history.
 * @property {(() => Promise<number>) | undefined} [screenshot] Takes a viewport screenshot; resolves to its size in bytes.
 * @property {((url: string) => Promise<void>) | undefined} [openTab] Opens a page in a new tab and makes it the active one.
 * @property {((expression: string) => Promise<string>) | undefined} [evaluate] Runs a JavaScript expression in the page through the tool's script tool; resolves to whatever text the tool returns.
 * @property {(() => Promise<string[]>) | undefined} [toolNames] The names of the tools (or commands) this surface gives an agent.
 * @property {(() => Promise<string>) | undefined} [cookies] Everything the tool's cookie tool returns for the page.
 * @property {(() => Promise<string>) | undefined} [requests] Everything the tool's network tools return about the page's requests, headers included.
 * @property {(() => Promise<string>) | undefined} [responseBody] The body of the request to /__secret, through the tool's network tools.
 * @property {(() => number[]) | undefined} [detached] Processes the tool started that are not children of the harness.
 * @property {() => Promise<void>} close Ends the tool and its browser.
 */

/** How long a step looks for its control before it fails. */
/**
 * The folder whose node_modules (and Python environment) hold the comparison tools: EBA_TOOLS,
 * or `.suitecut/bench-tools` at the top of the repository.
 * @returns {string} The folder's path.
 */
export const toolsFolder = () =>
  process.env.EBA_TOOLS ?? fileURLToPath(new URL('../../../.suitecut/bench-tools', import.meta.url))

/**
 * A result as the text of its file, without this machine's folders: a tool's error can quote
 * a path, and results are published.
 * @param {object} result What a run measured.
 * @returns {string} The file's content.
 */
export const published = (result) =>
  `${JSON.stringify(result, undefined, 2)}\n`
    .replaceAll(fileURLToPath(new URL('..', import.meta.url)).replace(/\/$/u, ''), '<eba>')
    .replaceAll(homedir(), '~')

export const FIND_MS = 6000
/** How long a tool may take over one action. */
export const ACTION_MS = 10000
/** How long a task's page has to report after the last step. */
export const REPORT_MS = 3000

export const now = () => performance.now()
export const sleep = (/** @type {number} */ ms) => delay(ms).then(() => undefined)

/**
 * The message of a thrown value.
 * @param {unknown} error What was thrown.
 * @returns {string} Its first line.
 */
export const message = (error) =>
  (error instanceof Error ? error.message : String(error)).split('\n')[0] ?? ''

/**
 * The middle value.
 * @param {number[]} values Samples.
 * @returns {number} Their median, or NaN for none.
 */
export const median = (values) => {
  const sorted = [...values].sort((a, b) => a - b)
  return sorted[Math.floor(sorted.length / 2)] ?? Number.NaN
}

/**
 * Fails a call that takes too long.
 * @template T
 * @param {Promise<T>} work The call.
 * @param {number} ms Its limit.
 * @param {string} what What to call it in the error.
 * @returns {Promise<T>} The call's result.
 */
export async function within(work, ms, what) {
  const limit = new AbortController()
  const timer = delay(ms, undefined, { signal: limit.signal }).then(() => {
    throw new Error(`${what} did not finish in ${String(ms)} ms`)
  })
  try {
    return await Promise.race([work, timer])
  } finally {
    limit.abort()
    timer.catch(() => undefined)
  }
}

/**
 * Lines of the form `- role "name" … ref=X`, as several tools print their snapshots.
 * @param {string} snapshot The snapshot text.
 * @param {RegExp} [line] One control per match: role, quoted name and reference as groups 1 to 3.
 * @returns {Control[]} Every control with a reference.
 */
export function outline(
  snapshot,
  line = /^\s*- ([\w-]+)(?: "((?:[^"\\]|\\.)*)")?[^\n]*?\bref=([A-Za-z0-9_-]+)/gmu,
) {
  const found = []
  for (const match of snapshot.matchAll(line)) {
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

/**
 * The first control whose role and name match.
 * @param {{ role: string, name: string }} target The step's patterns.
 * @param {Control[]} controls The snapshot's controls.
 * @returns {Control | undefined} The match.
 */
export function pick(target, controls) {
  const role = new RegExp(`^(?:${target.role})$`, 'iu')
  const name = new RegExp(target.name, 'iu')
  return controls.find((item) => role.test(item.role) && name.test(item.name.trim()))
}

/**
 * @typedef {object} TaskResult
 * @property {string} id The task.
 * @property {boolean} ok Whether the page reported what the task expects.
 * @property {number} ms From navigation to the report.
 * @property {number} snapshots Snapshots read.
 * @property {number} chars Characters of snapshot text read.
 * @property {number} snapshotMs Time inside the tool's snapshot calls.
 * @property {number} actionMs Time inside the tool's actions.
 * @property {number} repeats Times the last step was repeated because nothing had happened.
 * @property {boolean | undefined} [trusted] Whether the page saw the input as the browser's own (`isTrusted`).
 * @property {string | undefined} [unsupported] The action the tool does not have.
 * @property {string | undefined} [error] Why it failed.
 */

/** Thrown for a step whose action the driver does not implement. */
export class Unsupported extends Error {}

/**
 * Plays one task through a driver and asks the site what its page reported.
 * @param {EbaTask} task What to do and what the page must report.
 * @param {Driver} driver The tool that does it.
 * @param {Fixture} fixture The benchmark's site.
 * @param {string} run This attempt's name, unique among attempts.
 * @param {string} files The folder holding the files a task uploads.
 * @returns {Promise<TaskResult>} What happened.
 */
export async function play(task, driver, fixture, run, files) {
  /** @type {TaskResult} */
  const result = {
    id: task.id,
    ok: false,
    ms: 0,
    snapshots: 0,
    chars: 0,
    snapshotMs: 0,
    actionMs: 0,
    repeats: 0,
  }
  const start = now()
  /**
   * Reads snapshots until one lists the control.
   * @param {{ role: string, name: string }} target The control's patterns.
   * @returns {Promise<Control>} The control.
   */
  const find = async (target) => {
    const deadline = now() + FIND_MS
    for (;;) {
      const begin = now()
      const text = await within(driver.snapshot(), ACTION_MS, 'snapshot')
      result.snapshotMs += now() - begin
      result.snapshots++
      result.chars += text.length
      const found = pick(target, driver.controls(text))
      if (found) return found
      if (now() > deadline)
        throw new Error(`No ${target.role} named /${target.name}/ in the snapshot`)
      await sleep(250)
    }
  }
  /**
   * An optional action, or the error that marks the task unsupported.
   * @template {(...args: never[]) => Promise<void>} T
   * @param {T | undefined} action The driver's method.
   * @param {string} name What the action is called.
   * @returns {T} The method.
   */
  const need = (action, name) => {
    if (!action) throw new Unsupported(name)
    return action
  }
  /**
   * Performs one step.
   * @param {EbaStep} step What to do, and to which control.
   * @returns {Promise<void>} Once the tool has acted.
   */
  const perform = async (step) => {
    /** @type {() => Promise<void>} */
    let action
    if ('click' in step) {
      const { ref } = await find(step.click)
      const answer = step.dialog
      action = async () => {
        if (answer) await driver.beforeDialog?.(answer)
        await driver.click(ref)
        if (answer) await driver.afterDialog?.(answer)
      }
    } else if ('dblclick' in step) {
      const dblclick = need(driver.dblclick, 'double-click')
      const { ref } = await find(step.dblclick)
      action = () => dblclick(ref)
    } else if ('fill' in step) {
      const { ref } = await find(step.fill)
      action = () => driver.fill(ref, step.text)
    } else if ('set' in step) {
      const { ref } = await find(step.set)
      action = () => (driver.set ?? driver.fill)(ref, step.value)
    } else if ('select' in step) {
      const select = need(driver.select, 'select')
      const { ref } = await find(step.select)
      action = () => select(ref, step.option)
    } else if ('hover' in step) {
      const hover = need(driver.hover, 'hover')
      const { ref } = await find(step.hover)
      action = () => hover(ref)
    } else if ('press' in step) {
      action = () => driver.press(step.press)
    } else if ('upload' in step) {
      const upload = need(driver.upload, 'upload')
      const { ref } = await find(step.upload)
      action = () => upload(ref, `${files}/${step.file}`)
    } else if ('drag' in step) {
      const drag = need(driver.drag, 'drag')
      const from = await find(step.drag)
      const to = await find(step.to)
      action = () => drag(from.ref, to.ref)
    } else if ('tab' in step) {
      action = need(driver.newestTab, 'tabs')
    } else {
      action = need(driver.back, 'history')
    }
    const begin = now()
    try {
      await within(action(), ACTION_MS, 'action')
    } finally {
      result.actionMs += now() - begin
    }
  }
  /**
   * Waits for the task's page to report.
   * @param {number} ms How long.
   * @returns {Promise<import('../server.mjs').Reported | undefined>} The newest report.
   */
  const reported = async (ms) => {
    const deadline = now() + ms
    for (;;) {
      const report = fixture.reports(run).findLast((entry) => entry.task === task.id)
      if (report || now() > deadline) return report
      await sleep(50)
    }
  }
  try {
    await within(driver.goto(`${fixture.origin}/t/${task.id}?run=${run}`), 30000, 'navigation')
    const steps = task.steps ?? []
    const last = steps.at(-1)
    /**
     * The last step of a task that allows repeats: a tool that refuses it (the control is not
     * usable yet) is treated like one that did it to no effect, and tries again.
     * @returns {Promise<void>} Once the tool has acted or refused.
     */
    const attempt = async () => {
      if (!last) return
      try {
        await perform(last)
      } catch (error) {
        if (error instanceof Unsupported || !task.repeatLast || result.repeats >= 8) throw error
      }
    }
    for (const step of steps.slice(0, -1)) await perform(step)
    await attempt()
    let report = await reported(task.repeatLast ? 500 : REPORT_MS)
    while (!report && task.repeatLast && result.repeats < 8) {
      result.repeats++
      await sleep(1000)
      await attempt()
      report = await reported(500)
    }
    if (!report) throw new Error('The page reported nothing')
    result.ms = report.at - (Date.now() - (now() - start))
    if (typeof report.value.trusted === 'boolean') result.trusted = report.value.trusted
    const wrong = Object.entries(task.expect).filter(([key, value]) => report.value[key] !== value)
    if (wrong.length)
      throw new Error(
        `Reported ${wrong.map(([key]) => `${key}=${JSON.stringify(report.value[key])}`).join(', ')}`,
      )
    result.ok = true
  } catch (error) {
    if (error instanceof Unsupported) result.unsupported = error.message
    else result.error = message(error)
  }
  if (!result.ms) result.ms = now() - start
  return result
}
