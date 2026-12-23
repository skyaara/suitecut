// What a model can ask each browser tool to do, and where chains of those commands and growing
// pages stop each tool. research/controls.json lists the commands, the chains and the ramps; the
// seven files under results/limits are what benchmarks/eba/limits.mjs wrote on the dev box.
// Nothing here is a result typed in by hand.
import agentBrowserNewest from '../../../benchmarks/eba/results/limits/agent-browser-0.45.json'
import agentBrowser from '../../../benchmarks/eba/results/limits/agent-browser.json'
import browserUse from '../../../benchmarks/eba/results/limits/browser-use.json'
import devtools from '../../../benchmarks/eba/results/limits/chrome-devtools-mcp.json'
import playwright from '../../../benchmarks/eba/results/limits/playwright-mcp.json'
import released from '../../../benchmarks/eba/results/limits/suitecut-0.1.2.json'
import suitecut from '../../../benchmarks/eba/results/limits/suitecut.json'

import file from './research/controls.json'

/** Where a chain stopped, as limits.mjs writes it. An attempt's own copy carries the reply. */
export interface Broke {
  link: number
  control: string
  what: string
  why: string
  /** The start of the tool's last reply, at most 400 characters. */
  reply?: string
  /** The length of that reply. */
  replyChars?: number
}

interface ChainLine {
  id: string
  links: string[]
  ok: boolean
  broke?: Broke
  /** The page's marks that came from events the browser did not mark as its own. */
  untrusted: string[]
  attempts: { ok: boolean; broke?: Broke }[]
}

interface SizeLine {
  size: number
  ok: boolean
  error?: string
}

interface LimitLine {
  id: string
  sizes: number[]
  largest?: number
  results: SizeLine[]
}

export interface LimitRun {
  tool: string
  surface: string
  date: string
  version: string
  machine: { platform: string; cpu: string; cores: number; memoryGb: number; node: string }
  chains: ChainLine[]
  limits: LimitLine[]
}

/** One of the seven result files: a tool, or one build or version of it. */
export interface Column {
  key: string
  name: string
  run: LimitRun
}

export const columns: Column[] = [
  { key: 'suitecut', name: 'Suitecut source after 0.1.2', run: suitecut },
  { key: 'suitecut-released', name: 'Suitecut 0.1.2 (Linux source build)', run: released },
  { key: 'playwright', name: 'Playwright MCP', run: playwright },
  { key: 'devtools', name: 'Chrome DevTools MCP', run: devtools },
  { key: 'agent-browser', name: 'agent-browser 0.41.2', run: agentBrowser },
  { key: 'agent-browser-newest', name: 'agent-browser 0.45.0', run: agentBrowserNewest },
  { key: 'browser-use', name: 'browser-use', run: browserUse },
]

/** The five tools of controls.json. Two builds or versions of a tool share its driver. */
export const tools = [
  { key: 'suitecut', name: 'Suitecut' },
  { key: 'playwright-mcp', name: 'Playwright MCP' },
  { key: 'chrome-devtools-mcp', name: 'Chrome DevTools MCP' },
  { key: 'agent-browser', name: 'agent-browser' },
  { key: 'browser-use', name: 'browser-use' },
]

export const count = (value: number): string => value.toLocaleString('en-US')
const lower = (text: string): string => text.charAt(0).toLowerCase() + text.slice(1)
export const upper = (text: string): string => text.charAt(0).toUpperCase() + text.slice(1)
const and = new Intl.ListFormat('en-GB', { style: 'long', type: 'conjunction' })
export const list = (names: string[]): string => and.format(names)

/**
 * How a tool has a command: as one call of its own, put together by the driver from other
 * calls of the same tool, or not at all.
 */
export type Having = 'one' | 'built' | 'none'

/**
 * The cells where the driver builds a command, read from the notes in controls.json: more than
 * one call of the tool, or a raw protocol line where the tool has no action. `wait` is the
 * snapshot read again and `set` is the tool's fill, for every tool.
 */
const built: Record<string, string[] | 'every'> = {
  wait: 'every',
  set: 'every',
  rightclick: ['agent-browser', 'browser-use'],
  type: ['chrome-devtools-mcp', 'browser-use'],
  upload: ['playwright-mcp', 'browser-use'],
}

const call = (key: string, tool: string): string | null => {
  const calls: Record<string, string | null> | undefined = file.controls.find(
    (control) => control.key === key,
  )?.tools
  return calls?.[tool] ?? null
}

/** Every command, with how each of the five tools has it and the tool's own call for it. */
export const commands = file.controls.map((control) => ({
  key: control.key,
  name: control.name,
  what: control.what,
  note: control.note,
  cells: tools.map((tool) => {
    const builds = built[control.key]
    const isBuilt = builds === 'every' || builds?.includes(tool.key) === true
    // A slider or a date is set with the tool's fill, which is the call to name.
    const own =
      call(control.key, tool.key) ?? (control.key === 'set' ? call('fill', tool.key) : null)
    const having: Having = own === null ? 'none' : isBuilt ? 'built' : 'one'
    return { having, call: own ?? '' }
  }),
}))

const commandName = (key: string): string =>
  commands.find((command) => command.key === key)?.name ?? key

/** The commands no tool has. */
export const lackedByEvery = commands
  .filter((command) => command.cells.every((cell) => cell.having === 'none'))
  .map((command) => lower(command.name))

/** For each tool, the commands it lacks that some other tool has. */
export const lacking = tools.map((tool, index) => ({
  name: tool.name,
  lacks: commands
    .filter(
      (command) =>
        command.cells[index]?.having === 'none' &&
        command.cells.some((cell) => cell.having !== 'none'),
    )
    .map((command) => lower(command.name)),
}))

/** A reply is shown when the tool was called for the link. A missing action is never called. */
const noAction = (why: string): boolean => /^the tool has no .+ action$/.test(why)

/** The columns whose chain broke in the same way, shown once. */
export interface Break {
  columns: string[]
  link: number
  /** The command the link is about, by its name. */
  control: string
  what: string
  why: string
  /** Whether the tool has no action for the link, so that nothing was called. */
  missing: boolean
  reply: string
  replyChars: number
}

/** Every chain, with how it went in each of the seven columns. */
export const chains = file.chains.map((chain) => {
  const lines = columns.map((column) => {
    const line = column.run.chains.find((item) => item.id === chain.id)
    if (!line) throw new Error(`${column.name} has no result for ${chain.id}`)
    return { column, line }
  })
  const breaks: Break[] = []
  for (const { column, line } of lines) {
    if (line.ok || !line.broke) continue
    const at = line.broke
    // The reply is kept with the attempts. The three stop at the same link in every file.
    const said = line.attempts.find((attempt) => attempt.broke?.link === at.link)?.broke
    const missing = noAction(at.why)
    const reply = missing ? '' : (said?.reply ?? '')
    const same = breaks.find(
      (other) =>
        other.link === at.link &&
        other.what === at.what &&
        other.why === at.why &&
        other.reply === reply,
    )
    if (same) same.columns.push(column.name)
    else
      breaks.push({
        columns: [column.name],
        link: at.link,
        control: commandName(at.control),
        what: at.what,
        why: at.why,
        missing,
        reply,
        replyChars: said?.replyChars ?? reply.length,
      })
  }
  return {
    id: chain.id,
    name: chain.name,
    what: chain.what,
    links: chain.links.map(commandName),
    cells: lines.map(({ line }) => ({
      held: line.ok,
      link: line.broke?.link,
      control: line.broke ? lower(commandName(line.broke.control)) : '',
      untrusted: line.untrusted.length > 0,
    })),
    breaks,
    held: lines.filter(({ line }) => line.ok).map(({ column }) => column.name),
  }
})

/** How many chains held in each column. */
export const heldCounts = columns.map(
  (column) => column.run.chains.filter((line) => line.ok).length,
)

/** The chains that broke in at least one column. */
export const brokenChains = chains.filter((chain) => chain.breaks.length > 0)

/** Cells where the chain held and the page saw a link as an event that was not the browser's own. */
export const heldUntrusted = chains.flatMap((chain) =>
  chain.cells.filter((cell) => cell.held && cell.untrusted),
).length

/** Every ramp, with the largest size that passed in each column and what stopped it earlier. */
export const ramps = file.limits.map((ramp) => {
  const top = ramp.sizes.at(-1) ?? 0
  const cells = columns.map((column) => {
    const line = column.run.limits.find((item) => item.id === ramp.id)
    if (!line) throw new Error(`${column.name} has no result for ${ramp.id}`)
    const failed = line.results.find((result) => !result.ok)
    return {
      column: column.name,
      largest: line.largest,
      below: line.largest !== top,
      failedAt: failed?.size,
      error: failed?.error ?? '',
    }
  })
  return {
    id: ramp.id,
    name: ramp.name,
    what: ramp.what,
    grows: ramp.grows,
    sizes: ramp.sizes,
    top,
    cells,
    below: cells.filter((cell) => cell.below),
  }
})

const unique = (values: string[]): string[] => [...new Set(values)]

/** The machines the seven files name: one, when they were all run on the same box. */
export const machines = unique(
  columns.map(({ run }) => {
    const { platform, cpu, cores, memoryGb, node } = run.machine
    return `${platform}, ${cpu}, ${String(cores)} cores, ${String(memoryGb)} GB of memory, Node ${node}`
  }),
)

/** The days the seven files were written on, in UTC. */
export const days = unique(
  columns.map(({ run }) =>
    new Date(run.date).toLocaleDateString('en-GB', {
      day: 'numeric',
      month: 'long',
      year: 'numeric',
      timeZone: 'UTC',
    }),
  ),
)

/** The time of day a file was written at, in UTC. */
export const writtenAt = (run: LimitRun): string => `${run.date.slice(11, 16)} UTC`
