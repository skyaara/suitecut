// What the Measurements section of the benchmark map shows: the seven stages of measuring browser
// tools in the order we did them, what each records, and the lists its cards print. The numbers
// come from the result files; nothing here is a result typed in by hand.
import summary from '../../../../../benchmarks/eba/results/summary.json'
import { probeColumns, probeDate, probeRows, probesSame } from '../../../data/probes.js'
import { type SectionKind } from '../kinds.js'

export const toolNames: Record<string, string> = {
  suitecut: 'Suitecut',
  'playwright-mcp': 'Playwright MCP',
  'chrome-devtools-mcp': 'Chrome DevTools MCP',
  'agent-browser': 'agent-browser',
  'browser-use': 'browser-use',
}
export const toolName = (tool: string): string => toolNames[tool] ?? tool
export const count = (value: number | undefined): string => (value ?? 0).toLocaleString('en-US')

export const scripted = summary.tasks.filter((task) => task.scripted)
export const runs = summary.tools
const agentTasks = summary.tasks.filter((task) => task.agent)
const controlDate = summary.date.slice(0, 10)
const everyAgent = runs.filter((run) => run.agent?.passed === run.agent?.total)
const agentChars = everyAgent.map((run) => run.agent?.chars ?? 0)

const probeCount = probeRows.length
const controlled = probeColumns.flatMap((column) =>
  column.run.probes.flatMap((probe) => (probe.control === undefined ? [] : [probe.control])),
)

/** The things a stage can record. A lane on the board follows each one from where it starts. */
export const signals = [
  { key: 'page', name: 'What the page saw happen' },
  { key: 'trusted', name: 'Whether the input was the browser’s own' },
  { key: 'time', name: 'Time taken' },
  { key: 'snapshot', name: 'Size of the page as the tool gives it' },
  { key: 'commands', name: 'Commands a model needed' },
  { key: 'reports', name: 'What users report failing' },
  { key: 'error', name: 'Whether the tool’s call returned an error' },
  { key: 'refusal', name: 'How long a refusal took' },
  { key: 'control', name: 'The same action without the trap' },
  { key: 'reply', name: 'The tool’s reply, and its length' },
  { key: 'states', name: 'Control states the snapshot shows' },
  { key: 'once', name: 'Actions per press, and key events' },
  { key: 'recovery', name: 'What happens after a refused step' },
  { key: 'outside', name: 'A score other people publish' },
] as const
export type Signal = (typeof signals)[number]['key']
export const signalName = (signal: Signal): string =>
  signals.find((item) => item.key === signal)?.name ?? signal

export interface Stage {
  /** The card's id on the board, and so its link. */
  id: string
  when: string
  name: string
  size: string
  records: Signal[]
  found: string[]
  missing: string[]
}

export const stages: Stage[] = [
  {
    id: 'control-track',
    when: controlDate,
    name: 'Control track',
    size: `${String(scripted.length)} scripted tasks, three attempts, five tools. A script plays each task through the tool’s own snapshot and actions.`,
    records: ['page', 'trusted', 'time', 'snapshot'],
    found: [
      runs
        .map(
          (run) =>
            `${toolName(run.tool)} ${String(run.control.passed)} of ${String(run.control.total)}`,
        )
        .join(', ') + '.',
      'Closed shadow roots stopped Suitecut and Playwright MCP. A slider, a date field and a frame inside a frame stopped agent-browser.',
    ],
    missing: [
      'Whether a model can use the tool.',
      'What a tool says when a step cannot work: every task here can be done.',
    ],
  },
  {
    id: 'agent-track',
    when: controlDate,
    name: 'Agent track',
    size: `${String(agentTasks.length)} tasks, one model driving each tool, 40 commands allowed for a task.`,
    records: ['page', 'commands', 'snapshot'],
    found: [
      `${String(everyAgent.length)} tools passed every task. They read between ${count(Math.min(...agentChars))} and ${count(Math.max(...agentChars))} characters to do it.`,
      'On the 3,000-row list Suitecut used all 40 commands; agent-browser used 19.',
    ],
    missing: [
      'Why the tools differ: the tasks are short and four tools pass them all.',
      'Which pages fail outside the ones we wrote.',
    ],
  },
  {
    id: 'tracker-reading',
    when: '2026-12-13',
    name: 'Tracker reading',
    size: 'The issue trackers of four tools, read for failures on a page and not in setup.',
    records: ['reports'],
    found: [
      'Eleven classes of failure.',
      'Reported most: a tool says done when nothing happened, references that outlive the page, frames, dialogs, tabs.',
    ],
    missing: [
      'Whether a report still holds at the version we run.',
      'Whether it holds for the other tools.',
    ],
  },
  {
    id: 'probes-first-run',
    when: '2026-12-13',
    name: 'Probes, first run',
    size: '23 pages of one or two steps, each built from a reported failure. Three attempts, five tools.',
    records: ['page', 'trusted', 'error', 'refusal'],
    found: [
      'agent-browser 0.41.2 pressed “Delete account” with a reference from the page before, and emptied a read-only field. Both returned success.',
      'Five gaps in Suitecut 0.1.2, fixed in the source since.',
      'Every tool did 11 of the 23 pages with nothing to note.',
    ],
    missing: [
      'Whether a refusal came from the trap or from a page that does not work.',
      'What the reply told the model.',
      'What a snapshot shows of a control’s state.',
    ],
  },
  {
    id: 'probes-audited',
    when: probeDate,
    name: 'Probes, audited',
    size: `${String(probeCount)} pages. Each trap page is also run without its trap. agent-browser is run at 0.41.2 and at 0.45.0, Suitecut at 0.1.2 and at the fixed source.`,
    records: [
      'page',
      'trusted',
      'time',
      'snapshot',
      'error',
      'refusal',
      'control',
      'reply',
      'states',
      'once',
    ],
    found: [
      `All ${String(controlled.length)} control runs did the action, so every refusal comes from its trap.`,
      'agent-browser 0.45.0 refuses both wrong actions that 0.41.2 returned as success.',
      'Letters in a number field: three of seven columns return success and empty the field.',
      'Only Chrome DevTools MCP’s snapshot shows all ten control states. Suitecut’s leaves out a field’s value.',
      'One wrong click by Suitecut 0.1.2 on a moving target, in 27 attempts.',
      `Every tool did ${String(probesSame.length)} of the ${String(probeCount)} pages with nothing to note.`,
    ],
    missing: [
      'What a model does with a reply.',
      'What a failure costs over a long task: one or two steps hide it.',
    ],
  },
  {
    id: 'benchmark-tasks',
    when: '2026-12-13 and 14',
    name: 'Benchmark tasks',
    size: 'Long tasks on pages we host, built from the failures that reproduced. A model drives each tool; every step is recorded as the probes record it.',
    records: [
      'page',
      'trusted',
      'time',
      'snapshot',
      'commands',
      'error',
      'refusal',
      'control',
      'reply',
      'states',
      'once',
      'recovery',
    ],
    found: [
      'Version 0.2, 48 tasks, five tools: Chrome DevTools MCP and Playwright MCP 48, Suitecut 47, browser-use 43, agent-browser 41.',
      'Version 0.3, 72 tasks on real content: Suitecut 70 with its default tools, 72 with its debug tools, no false done.',
      'A dialog a page opened right after another could not be answered; fixed in the source.',
    ],
    missing: ['Whether our own tasks favour our own tool.'],
  },
  {
    id: 'outside-check',
    when: 'Not run',
    name: 'Outside check',
    size: 'WebArena-Verified, the 258 tasks of its hard subset, run beside our score and not as the headline.',
    records: ['page', 'outside'],
    found: ['Nothing yet.'],
    missing: [],
  },
]

/** Where each signal's lane starts and ends, as grid lines. */
export const lanes = signals.map((signal) => {
  const at = stages.flatMap((stage, index) => (stage.records.includes(signal.key) ? [index] : []))
  return { ...signal, at, first: (at[0] ?? 0) + 1, last: (at.at(-1) ?? 0) + 1 }
})
/** The stage, counted from one, that is the first to record a signal. */
export const firstAt = (signal: Signal): number | undefined =>
  lanes.find((lane) => lane.key === signal)?.first

export const classes = [
  'An action that did nothing is reported as done',
  'A reference used after the page changed',
  'Frames beyond the plain case',
  'A dialog that stalls the session',
  'New tabs and popups',
  'A control drawn over or beside the real one',
  'A large page, or a dialog over one',
  'A control with no usable name',
  'A field a framework controls',
  'Downloads and dropped files',
  'Canvas',
]

/** What one step of a benchmark task would keep, and the stage that showed it is needed. */
export const stepRecord = [
  ['The call', 'The tool’s action and its arguments, as the model issued it.'],
  ['What the page saw', 'The page’s own report after the step: which control, how many times.'],
  ['What the tool said', 'Error or not, the reply’s text, its length, and the time it took.'],
  ['What the model read', 'Characters of snapshot and reply the step put in front of the model.'],
  [
    'Agreement',
    'Whether the reply and the page tell the same story. A success the page never saw counts against the tool, a refusal with the cause does not.',
  ],
  [
    'After a refusal',
    'How many more commands until the task is back on its way, or whether it never is.',
  ],
]

export const families = [
  'A step that cannot work, in the middle of a task that can',
  'References kept across a navigation, a route change and a removed element',
  'A tab that opens, is used and closes itself',
  'Dialogs from a frame, during load and on leaving',
  'Controls drawn over a hidden native one',
  'Fields that listen for keys',
]

export interface Group {
  id: string
  name: string
  kind: SectionKind
  /** The first and last stage in the box, counted from one. */
  from: number
  to: number
  run: boolean
}

// The stages are of three kinds, and each run of stages of one kind sits in a box of that kind's
// colour: our own benchmark, research into what to measure, and a benchmark other people
// publish. A box with a dashed edge holds a stage that has not been run.
export const groups: Group[] = [
  { id: 'our-benchmark', name: 'Our benchmark', kind: 'ours', from: 1, to: 2, run: true },
  { id: 'research', name: 'Research', kind: 'research', from: 3, to: 5, run: true },
  {
    id: 'next-version',
    name: 'Our benchmark, next version',
    kind: 'ours',
    from: 6,
    to: 6,
    run: true,
  },
  {
    id: 'public-benchmark',
    name: 'Public benchmark',
    kind: 'public',
    from: 7,
    to: 7,
    run: false,
  },
]
