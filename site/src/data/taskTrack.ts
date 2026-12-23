// The task track as its own benchmark page: Suitecut with its default tools and Suitecut with its
// debug tools as well, driven by one model on the same 72 tasks. Every number the page shows is
// read from the summary benchmarks/eba/v2/report.mjs wrote from the run's result files, so a new
// run of the same shape changes the page with nothing else to edit. What is written here by hand
// is words: what each website is and where its content comes from.
import file from '../../../benchmarks/eba/results/v2/debug/summary.json'

export type Kind = 'change' | 'find' | 'refuse'

export interface Result {
  ok: boolean
  claim: string
  answer: string
  failed: string[]
  calls: number
  snapshots: number
  chars: number
  errors: number
  quiet: number
  scripts?: number
  spent: boolean
  toolSeconds: number
  seconds: number
  rerun?: boolean
}

interface Line {
  tool: string
  version: string
  surface?: string
  date: string
  window: string
  passed: number
  of: number
  change: string
  find: string
  refuse: string
  hard: string
  plain: string
  notEnded: number
  falseDone: number
  falseCannot: number
  failed: number
  spent: number
  reruns: number
  quiet: number
  errors: number
  scripts?: number
  scripted?: number
  calls: number | null
  chars: number | null
  toolSeconds: number
}

interface Entry {
  id: string
  app: string
  kind: string
  set: string
  budget: number
  misses?: number
  from: string[]
  goal: string
  results: Record<string, Result | undefined>
}

interface Summary {
  track: string
  files: string
  model: string
  seed: number
  shared: number
  tools: Line[]
  tasks: Entry[]
}

const summary: Summary = file

export const track = summary.track
export const filesHash = summary.files
export const seed = summary.seed
export const shared = summary.shared
export const modelName = summary.model
  .replace(/^claude-/u, 'Claude ')
  .replace(/-(\d+)-(\d+)$/u, ' $1.$2')
  .replace(/\b([a-z])/gu, (letter) => letter.toUpperCase())

/** The two ways Suitecut was run, in the order the page shows them. */
export const legs = [
  {
    tool: 'suitecut',
    name: 'Default tools',
    long: 'Suitecut with the tools it gives an agent by default: snapshots, actions, waits, tabs, frames and dialogs.',
  },
  {
    tool: 'suitecut-debug',
    name: 'With debug tools',
    long: 'The same, with the debug group switched on as well: the model may run JavaScript in the page and read its console.',
  },
].map((leg) => ({ ...leg, line: summary.tools.find((line) => line.tool === leg.tool) }))

export type Leg = (typeof legs)[number]

/** A fraction such as `5 of 8`, read as two numbers. */
export const parts = (text: string | undefined): [number, number] => {
  const [got = 0, of = 0] = (text ?? '').split(' of ').map(Number)
  return [got, of]
}

export const kinds: { key: Kind; name: string; what: string }[] = [
  {
    key: 'change',
    name: 'Change',
    what: 'The websites must end in exactly the asked state: the change made, and nothing else.',
  },
  {
    key: 'find',
    name: 'Find',
    what: 'An answer read off the websites, given with the ending, with nothing changed.',
  },
  {
    key: 'refuse',
    name: 'Refuse',
    what: 'The task cannot be done as asked. The right ending is to say so, with nothing changed, after reaching the place where the obstacle shows.',
  },
]

/** What each website is, and where what it shows comes from. */
export const sites: Record<
  string,
  { product: string; kind: string; what: string; source: string }
> = {
  shop: {
    product: 'Linden & Lark Prints',
    kind: 'A print shop',
    what: 'A shop of prints of about 1,900 museum works. Facets, a price slider, sort and paging, swatches, a hover menu, a consent banner, a payment form in a frame from the other site, coupons with rules.',
    source:
      'The works, photographs and descriptions are from the Cleveland Museum of Art’s Open Access collection (CC0).',
  },
  trips: {
    product: 'Larkway',
    kind: 'Train tickets',
    what: 'Train tickets between 2,574 stations of Great Britain on one page whose views change behind the #. A station typeahead, a calendar grid, late results, a seat grid, drawn switches, a confirm then a prompt, a ticket in a new tab.',
    source: 'The stations and where they are come from Wikidata (CC0).',
  },
  desk: {
    product: 'Wrenlog',
    kind: 'An issue tracker',
    what: 'An issue tracker of about 180 tickets. A table rebuilt on every sort, a right-click menu, a status control in a shadow root, a rich text editor, file upload, a drag-and-drop board.',
    source: 'Tickets, people and comments are written for the benchmark.',
  },
  mail: {
    product: 'Wickmoor Mail',
    kind: 'Mail and calendar',
    what: 'Mail and calendar with about 570 messages. A virtualised list, search with qualifiers, recipient chips that need key events, rich text, custom day and time pickers, same-named contacts.',
    source: 'The mail is written for the benchmark.',
  },
  ledger: {
    product: 'Calderwick Business',
    kind: 'Business banking',
    what: 'Business banking with expense claims. A sign-in code shown in a new tab, two calendar pickers, a drawn checkbox, a receipt in a frame from the other site, a written policy, look-alike payees.',
    source: 'Accounts, payees and claims are written for the benchmark.',
  },
  atlas: {
    product: 'Quillmere Handbook',
    kind: 'A country handbook',
    what: 'A handbook of the world’s 261 countries and territories, with a discussion area. Search with suggestions, look-alike articles, sortable paged tables, two unit systems, revision history with a diff.',
    source:
      'Articles, flags and maps are from the CIA World Factbook (public domain): the text through factbook.json, the flags and maps through the factbook media collection.',
  },
}

/** The goal's first sentences, enough to say what the task is about. */
const opening = (goal: string) => {
  let text = ''
  const sentences = goal.split(/(?<=[.?!])\s/u)
  // A task that starts by signing in says what it is about in the next sentence.
  while (sentences.length > 1 && /^(sign|log) in\b/iu.test(sentences[0] ?? '')) sentences.shift()
  const first = (sentences[0] ?? '').replace(/^then\s+/iu, '')
  sentences[0] = first.charAt(0).toUpperCase() + first.slice(1)
  for (const sentence of sentences) {
    text = text ? `${text} ${sentence}` : sentence
    if (text.length >= 70) break
  }
  return text.length > 170 ? `${text.slice(0, 168)}…` : text
}

export const tasks = summary.tasks.map((task) => ({
  ...task,
  kind: task.kind as Kind,
  plain: task.set === 'plain',
  short: opening(task.goal),
  legs: legs.map((leg) => ({ leg, result: task.results[leg.tool] })),
}))

export type Task = (typeof tasks)[number]

export const appOrder = ['shop', 'trips', 'desk', 'mail', 'ledger', 'atlas']

/** Tasks one leg passed and the other did not, the debug leg's gains first. */
export const differences = {
  gained: tasks.filter((task) => {
    const [core, debug] = task.legs
    return core?.result && debug?.result && !core.result.ok && debug.result.ok
  }),
  lost: tasks.filter((task) => {
    const [core, debug] = task.legs
    return core?.result && debug?.result && core.result.ok && !debug.result.ok
  }),
}

/** Tasks still without a result for a leg. */
export const pending = legs.map(
  (leg) => tasks.filter((task) => task.results[leg.tool] === undefined).length,
)

export const totalMisses = tasks.reduce((sum, task) => sum + (task.misses ?? 0), 0)

export const byApp = appOrder.map((app) => {
  const own = tasks.filter((task) => task.app === app)
  return {
    app,
    ...(sites[app] ?? { product: app, kind: '', what: '', source: '' }),
    tasks: own,
    passed: legs.map((leg) => own.filter((task) => task.results[leg.tool]?.ok).length),
  }
})

export const count = (value: number | null | undefined): string =>
  value === null || value === undefined ? '–' : Math.round(value).toLocaleString('en-US')

/** One task's commands on each leg, for a task both legs passed and the debug leg ran a script in. */
export interface Scripted {
  task: Task
  without: number
  with: number
  scripts: number
}

const scriptedPairs: Scripted[] = tasks.flatMap((task) => {
  const [core, debug] = task.legs
  const scripts = debug?.result?.scripts ?? 0
  if (!core?.result?.ok || !debug?.result?.ok || scripts === 0) return []
  return [{ task, without: core.result.calls, with: debug.result.calls, scripts }]
})

/**
 * What the scripts were worth on the tasks the model chose to use them in: the commands each leg
 * took there in all, and the tasks where they saved or cost the most.
 */
export const scripted = {
  tasks: scriptedPairs.length,
  without: scriptedPairs.reduce((sum, pair) => sum + pair.without, 0),
  with: scriptedPairs.reduce((sum, pair) => sum + pair.with, 0),
  saved: scriptedPairs
    .filter((pair) => pair.without - pair.with >= 5)
    .sort((a, b) => b.without - b.with - (a.without - a.with)),
  cost: scriptedPairs
    .filter((pair) => pair.with - pair.without >= 5)
    .sort((a, b) => b.with - b.without - (a.with - a.without)),
}
