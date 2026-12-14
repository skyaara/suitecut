// SPDX-License-Identifier: MIT
// The model-driven track. A language model is given a task's goal and this command line, which
// is the same for every tool: what differs is the snapshot text the tool gives it and whether
// the tool's actions do what was asked.
//
//   node benchmarks/eba/agent.mjs serve --tool suitecut --port 4870 [--out benchmarks/eba/results] [--model NAME]
//   node benchmarks/eba/agent.mjs --port 4870 begin form-combobox
//   node benchmarks/eba/agent.mjs --port 4870 snapshot
//   node benchmarks/eba/agent.mjs --port 4870 click e12
//   node benchmarks/eba/agent.mjs --port 4870 end
//
// `serve` holds one tool, its browser and the benchmark's site; the other commands are single
// calls to it. `end` records whether the task's page reported what the task expects, and the
// calls, snapshot text and time the model used. The model is never told whether it passed.
import console from 'node:console'
import { mkdirSync, writeFileSync } from 'node:fs'
import { createServer } from 'node:http'
import { dirname, join } from 'node:path'
import process from 'node:process'
import { fileURLToPath } from 'node:url'

import * as z from 'zod'

import { message, now, published, within } from './drivers/common.mjs'
import { drivers } from './drivers/index.mjs'
import { startFixture } from './server.mjs'
import { agentic } from './tasks.mjs'

const here = dirname(fileURLToPath(import.meta.url))
const files = join(here, 'files')
/** Commands a model may spend on one task; the next one is refused. */
const BUDGET = 40

const HELP = `Commands (each prints the tool's reply):
  begin <task>              opens the task's page and prints what to do
  snapshot                  the page as the tool describes it, with a reference for each control
  click <ref>               add "--dialog accept" or "--dialog dismiss" (and "--text <answer>" for
                            a prompt) when the click will open an alert, confirm or prompt
  dblclick <ref>
  fill <ref> <text>         replaces a text field's content
  set <ref> <value>         a slider or a date field (dates as YYYY-MM-DD)
  select <ref> <option>     an option of a select, by its label
  hover <ref>
  press <key> [times]       a key such as Enter, Tab, End, PageDown or a character
  upload <ref> <path>
  drag <ref> <ref>
  dialog accept|dismiss [text]   answers a dialog that is already open
  tab                       moves to the most recently opened tab
  back                      goes back in history
  end                       finishes the task
References come from the latest snapshot. Take a new snapshot after the page changes.`

const Call = z.object({ command: z.string(), args: z.array(z.string()) })

/**
 * The value that follows a flag on the command line.
 * @param {string[]} argv The arguments to search.
 * @param {string} flag The flag, with its dashes.
 * @returns {string | undefined} The value, when the flag is there.
 */
const option = (argv, flag) => {
  const at = argv.indexOf(flag)
  return at < 0 ? undefined : argv[at + 1]
}

/**
 * Holds one tool and answers the commands a model sends.
 * @param {string} tool The tool's name.
 * @param {number} port Where to listen, on 127.0.0.1.
 * @param {string} out The folder for the results file.
 * @param {string | undefined} model The model that will send the commands, for the record.
 * @returns {Promise<void>} Once listening.
 */
async function serve(tool, port, out, model) {
  const make = drivers[tool]
  if (!make) throw new Error(`Unknown tool: ${tool}`)
  const fixture = await startFixture()
  let driver = make()
  const version = await within(driver.launch(), 90000, 'launch')
  /** @type {{ id: string, run: string, start: number, calls: number, snapshots: number, chars: number, errors: number } | undefined} */
  let current
  /** @type {object[]} */
  const results = []
  const save = () => {
    mkdirSync(out, { recursive: true })
    writeFileSync(
      join(out, `agent-${tool}.json`),
      published({
        tool,
        model,
        surface: driver.surface,
        version,
        date: new Date().toISOString(),
        budget: BUDGET,
        tasks: results,
      }),
    )
  }
  /**
   * Runs one command.
   * @param {string} command The command's name.
   * @param {string[]} args Its arguments.
   * @returns {Promise<string>} What to print.
   */
  const run = async (command, args) => {
    if (command === 'help') return HELP
    if (command === 'begin') {
      const task = agentic.find((entry) => entry.id === args[0])
      if (!task) return `Unknown task. Tasks: ${agentic.map((entry) => entry.id).join(', ')}`
      const name = `agent-${tool}-${task.id}-${Date.now().toString(36)}`
      current = {
        id: task.id,
        run: name,
        start: now(),
        calls: 0,
        snapshots: 0,
        chars: 0,
        errors: 0,
      }
      try {
        await within(driver.goto(`${fixture.origin}/t/${task.id}?run=${name}`), 30000, 'navigation')
      } catch (error) {
        return `The page did not open: ${message(error)}`
      }
      const extra = task.id === 'upload-file' ? `\nThe file is ${join(files, 'receipt.txt')}` : ''
      return `Task ${task.id}: ${task.goal}${extra}\nThe page is open. Run "end" when you have done it.`
    }
    if (!current) return 'Run "begin <task>" first.'
    const state = current
    if (command === 'end') {
      const task = agentic.find((entry) => entry.id === state.id)
      const report = fixture.reports(state.run).at(-1)
      const ok =
        report !== undefined &&
        Object.entries(task?.expect ?? {}).every(([key, value]) => report.value[key] === value)
      results.push({
        id: state.id,
        ok,
        reported: report?.value,
        calls: state.calls,
        snapshots: state.snapshots,
        chars: state.chars,
        errors: state.errors,
        ms: Math.round(now() - state.start),
      })
      save()
      current = undefined
      // The next task starts from a fresh browser, whatever this one left behind.
      try {
        await within(driver.close(), 30000, 'close')
      } catch {
        // A tool that will not close is replaced all the same.
      }
      driver = make()
      await within(driver.launch(), 90000, 'launch')
      return 'Recorded.'
    }
    if (state.calls >= BUDGET)
      return `No commands left for this task (${String(BUDGET)}). Run "end".`
    state.calls++
    /**
     * A required argument.
     * @param {number} index Its position.
     * @returns {string} The argument.
     */
    const need = (index) => {
      const value = args[index]
      if (value === undefined) throw new Error('This command needs another argument; run "help".')
      return value
    }
    /**
     * An action the tool may not have.
     * @template T
     * @param {T | undefined} action The driver's method.
     * @returns {T} The method.
     */
    const has = (action) => {
      if (!action) throw new Error('This tool has no such action.')
      return action
    }
    try {
      if (command === 'snapshot') {
        const text = await within(driver.snapshot(), 30000, 'snapshot')
        state.snapshots++
        state.chars += text.length
        return text
      }
      if (command === 'click') {
        const kind = option(args, '--dialog')
        if (kind === undefined) {
          await within(driver.click(need(0)), 20000, 'click')
        } else {
          const answer = { accept: kind === 'accept', text: option(args, '--text') }
          await within(
            (async () => {
              await driver.beforeDialog?.(answer)
              await driver.click(need(0))
              await driver.afterDialog?.(answer)
            })(),
            20000,
            'click',
          )
        }
      } else if (command === 'dblclick') await within(has(driver.dblclick)(need(0)), 20000, command)
      else if (command === 'fill') await within(driver.fill(need(0), need(1)), 20000, command)
      else if (command === 'set')
        await within((driver.set ?? driver.fill)(need(0), need(1)), 20000, command)
      else if (command === 'select')
        await within(has(driver.select)(need(0), need(1)), 20000, command)
      else if (command === 'hover') await within(has(driver.hover)(need(0)), 20000, command)
      else if (command === 'press') {
        const times = Math.min(200, Math.max(1, Number(args[1] ?? '1') || 1))
        for (let count = 0; count < times; count++)
          await within(driver.press(need(0)), 20000, command)
      } else if (command === 'upload')
        await within(has(driver.upload)(need(0), need(1)), 20000, command)
      else if (command === 'drag') await within(has(driver.drag)(need(0), need(1)), 20000, command)
      else if (command === 'dialog')
        await within(
          has(driver.afterDialog)({ accept: need(0) === 'accept', text: args[1] }),
          20000,
          command,
        )
      else if (command === 'tab') await within(has(driver.newestTab)(), 20000, command)
      else if (command === 'back') await within(has(driver.back)(), 20000, command)
      else return `Unknown command: ${command}\n${HELP}`
      return 'Done.'
    } catch (error) {
      state.errors++
      return `Error: ${message(error)}`
    }
  }
  /** One command at a time: a model that sends two at once still gets them in order. */
  let queue = Promise.resolve()
  const server = createServer((request, response) => {
    // Only this file's own client: a web page open during the run can send a
    // simple cross-site POST to localhost, but not one with a JSON content type
    // and without an Origin header.
    if (
      request.headers.origin !== undefined ||
      request.headers['content-type'] !== 'application/json'
    ) {
      response.statusCode = 403
      response.end()
      return
    }
    let text = ''
    request.on('data', (chunk) => (text += String(chunk)))
    request.on('end', () => {
      queue = queue.then(async () => {
        let reply
        try {
          const call = Call.parse(JSON.parse(text))
          if (call.command === 'stop') {
            save()
            response.end('Stopped.\n')
            await within(driver.close(), 30000, 'close').catch(() => undefined)
            await fixture.close()
            server.close()
            return
          }
          reply = await run(call.command, call.args)
        } catch (error) {
          reply = `Error: ${message(error)}`
        }
        response.end(`${reply}\n`)
      })
    })
  })
  server.listen(port, '127.0.0.1')
  console.log(`${tool} ${version} ready on ${String(port)}`)
}

const argv = process.argv.slice(2)
if (argv[0] === 'serve') {
  await serve(
    option(argv, '--tool') ?? '',
    Number(option(argv, '--port') ?? '4870'),
    option(argv, '--out') ?? join(here, 'results'),
    option(argv, '--model'),
  )
} else {
  const port = option(argv, '--port') ?? '4870'
  const rest = argv.filter((value, index) => value !== '--port' && argv[index - 1] !== '--port')
  const reply = await globalThis.fetch(`http://127.0.0.1:${port}/`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ command: rest[0] ?? 'help', args: rest.slice(1) }),
  })
  process.stdout.write(await reply.text())
}
