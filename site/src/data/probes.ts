// The probe run's result files, shaped once for the pages that show them. The files are
// written by benchmarks/eba/probes.mjs; nothing here is typed in by hand.
import agentBrowserNewest from '../../../benchmarks/eba/results/probes/agent-browser-0.45.json'
import agentBrowser from '../../../benchmarks/eba/results/probes/agent-browser.json'
import browserUse from '../../../benchmarks/eba/results/probes/browser-use.json'
import devtools from '../../../benchmarks/eba/results/probes/chrome-devtools-mcp.json'
import playwright from '../../../benchmarks/eba/results/probes/playwright-mcp.json'
import released from '../../../benchmarks/eba/results/probes/suitecut-0.1.2.json'
import suitecut from '../../../benchmarks/eba/results/probes/suitecut.json'

export interface ProbeAttempt {
  outcome: string
  detail?: string
  saidMs?: number
  reply?: string
  replyChars?: number
  snapshotChars?: number
  shown?: Record<string, boolean>
  ok: boolean
}

export interface ProbeLine {
  id: string
  about: string
  title: string
  ok: boolean
  outcome: string
  /** What the same action did on the page without its trap: `done`, or why it failed. */
  control?: string
  attempts: ProbeAttempt[]
}

export interface ProbeRun {
  tool: string
  version?: string
  date: string
  probes: ProbeLine[]
}

export interface ProbeColumn {
  key: string
  name: string
  /** Our own tool: shown, and left out of statements about the other tools. */
  ours: boolean
  run: ProbeRun
}

export const probeColumns: ProbeColumn[] = [
  { key: 'released', name: 'Suitecut 0.1.2', ours: true, run: released },
  {
    key: 'suitecut',
    name: 'Suitecut, fixed source',
    ours: true,
    run: suitecut,
  },
  {
    key: 'playwright',
    name: 'Playwright MCP',
    ours: false,
    run: playwright,
  },
  {
    key: 'devtools',
    name: 'Chrome DevTools MCP',
    ours: false,
    run: devtools,
  },
  {
    key: 'agent-browser',
    name: 'agent-browser 0.41.2',
    ours: false,
    run: agentBrowser,
  },
  {
    key: 'agent-browser-newest',
    name: 'agent-browser 0.45.0',
    ours: false,
    run: agentBrowserNewest,
  },
  { key: 'browser-use', name: 'browser-use', ours: false, run: browserUse },
]

export const probeDate = String(probeColumns[1]?.run.date).slice(0, 10)

/** A space that does not break, between a number and its unit. */
const NBSP = '\u00a0'

/** The middle of a list of numbers. */
export const middle = (values: number[]): number | undefined =>
  [...values].sort((a, b) => a - b)[Math.floor(values.length / 2)]

/** A time as a person reads it: milliseconds under a second, seconds above. */
export const wait = (ms: number): string =>
  ms < 1000 ? `${String(Math.round(ms))}${NBSP}ms` : `${(ms / 1000).toFixed(1)}${NBSP}s`

export const probeLine = (run: ProbeRun, id: string): ProbeLine | undefined =>
  run.probes.find((item) => item.id === id)

/**
 * One cell: what the tool did on a probe. A refusal carries the time it took, and so does
 * anything else that took over two seconds, which is then worth a look whatever the outcome.
 */
export const probeCell = (run: ProbeRun, id: string): { text: string; ok: boolean } => {
  const probe = probeLine(run, id)
  if (!probe) return { text: 'not run', ok: true }
  const took = middle(
    probe.attempts.flatMap((attempt) => (attempt.saidMs === undefined ? [] : [attempt.saidMs])),
  )
  const refused = probe.outcome === 'refused'
  const slow = took !== undefined && took > 2000 && !refused
  return {
    text:
      took !== undefined && (refused || slow)
        ? `${probe.outcome} after ${wait(took)}`
        : probe.outcome,
    ok: probe.ok && !slow,
  }
}

/** Every probe of the newest run, with each column's cell. */
export const probeRows = (probeColumns[1]?.run.probes ?? []).map((probe) => ({
  id: probe.id,
  about: probe.about,
  title: probe.title,
  cells: probeColumns.map((column) => probeCell(column.run, probe.id)),
}))

/** Probes every tool did with nothing to note, and the rest. */
export const probesSame = probeRows.filter((row) =>
  row.cells.every((cell) => cell.ok && cell.text === 'done'),
)
export const probesNoted = probeRows.filter((row) => !probesSame.includes(row))

/** The middle value of one field over a probe's attempts. */
export const probeMiddle = (
  run: ProbeRun,
  id: string,
  field: 'saidMs' | 'replyChars' | 'snapshotChars',
): number | undefined =>
  middle((probeLine(run, id)?.attempts ?? []).flatMap((attempt) => attempt[field] ?? []))

/** The first reply a tool gave on a probe, as recorded. */
export const probeReply = (run: ProbeRun, id: string): string =>
  probeLine(run, id)?.attempts.find((attempt) => attempt.reply)?.reply ?? ''

/** The states of the state page, and which of them each tool's snapshot showed. */
const statePage = 'probe-state-shown'
const stateNames = Object.keys(
  (probeColumns[1] && probeLine(probeColumns[1].run, statePage)?.attempts[0]?.shown) ?? {},
)
export const probeStates = stateNames.map((state) => ({
  state,
  shown: probeColumns.map(
    (column) =>
      probeLine(column.run, statePage)?.attempts.every((attempt) => attempt.shown?.[state]) ??
      false,
  ),
}))
