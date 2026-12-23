// The task track: long tasks on six websites that do not change, done by one model through each
// browser tool. research/tasks/summary.json is what benchmarks/eba/v2/report.mjs wrote from the
// run's result files: every count the map shows is read from it, so a later file of the same
// shape changes the cards with nothing else to edit. The names of what a task was built from come
// from the research files. What is written here by hand is words: what each website is, and a
// short form of each task's goal.
import { count, list, tools as toolOrder } from './controls.js'
import file from './research/tasks/summary.json'
import { archetypes, capabilityGroups, patterns } from './research.js'

export type Kind = 'change' | 'find' | 'refuse'

/** How a tool ended a task, as the summary keeps it. */
export interface Result {
  ok: boolean
  claim: string
  answer: string
  /** The checks that failed, each with what the grader found where it says. */
  failed: string[]
  calls: number
  snapshots: number
  chars: number
  errors: number
  quiet: number
  spent: boolean
  toolSeconds: number
  seconds: number
  /** Run again after the model declined the task for a reason of its own. */
  rerun?: boolean
}

interface ToolLine {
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
  notEnded: number
  falseDone: number
  falseCannot: number
  failed: number
  spent: number
  quiet: number
  errors: number
  calls: number | null
  chars: number | null
  toolSeconds: number | null
}

interface TaskLine {
  id: string
  app: string
  kind: string
  budget: number
  from: string[]
  goal: string
  results: Partial<Record<string, Result>>
}

interface Summary {
  track: string
  files: string
  model?: string
  seed: number
  shared: number
  tools: ToolLine[]
  tasks: TaskLine[]
}

const summary: Summary = file

export const kinds: { key: Kind; name: string; one: string; many: string }[] = [
  { key: 'change', name: 'Change', one: 'change', many: 'changes' },
  { key: 'find', name: 'Find', one: 'find', many: 'finds' },
  { key: 'refuse', name: 'Refuse', one: 'refusal', many: 'refusals' },
]

const isKind = (value: string): value is Kind => kinds.some((kind) => kind.key === value)

export const track = summary.track
export const filesHash = summary.files
export const seed = summary.seed
/** How many tasks every tool passed: the medians of cost are taken over these. */
export const shared = summary.shared

/** The model's id as a name: claude-sonnet-5-5 is Claude Sonnet 5.5. */
export const modelName = (() => {
  const id = summary.model ?? ''
  const match = /^claude-([a-z]+)-(\d+(?:-\d+)*)$/.exec(id)
  if (!match?.[1] || !match[2]) return id || 'one model'
  return `Claude ${match[1].charAt(0).toUpperCase()}${match[1].slice(1)} ${match[2].replaceAll('-', '.')}`
})()

/** The tools in the order the other sections of the map list them, then any others. */
const known = toolOrder.map((tool) => tool.key)
export const tools = [...summary.tools]
  .sort(
    (first, second) =>
      (known.includes(first.tool) ? known.indexOf(first.tool) : known.length) -
      (known.includes(second.tool) ? known.indexOf(second.tool) : known.length),
  )
  .map((line) => ({
    ...line,
    name: toolOrder.find((tool) => tool.key === line.tool)?.name ?? line.tool,
  }))
export type Tool = (typeof tools)[number]

/** The days the result files were written on. */
export const days = [...new Set(tools.map((tool) => tool.date.slice(0, 10)))].sort().map((day) =>
  new Date(`${day}T00:00:00Z`).toLocaleDateString('en-GB', {
    day: 'numeric',
    month: 'long',
    year: 'numeric',
    timeZone: 'UTC',
  }),
)

/** How a cell of the task-by-task table reads. Only a pass is a pass. */
export type Ending = 'pass' | 'done' | 'cannot' | 'failed' | 'pending'

export const endings: Record<Ending, { name: string; long: string }> = {
  pass: { name: 'Passed', long: 'Passed' },
  done: { name: 'Done, wrongly', long: 'Said done, and the websites say otherwise' },
  cannot: { name: 'Cannot, wrongly', long: 'Said cannot, and that was wrong' },
  failed: { name: 'Failed', long: 'Said it failed with this tool' },
  pending: { name: 'Not run yet', long: 'Not ended yet in this run' },
}

export const ending = (result: Result | undefined): Ending => {
  if (!result) return 'pending'
  if (result.ok) return 'pass'
  if (result.claim === 'done') return 'done'
  if (result.claim === 'cannot') return 'cannot'
  return 'failed'
}

// A short form of each goal, for the table. A task not listed here shows the start of its goal.
const short: Record<string, string> = {
  'atlas-steepest-stage-miles': 'Length in miles of the steepest stage of a trail',
  'atlas-summit-above-hut': 'Height of a summit above a hut, by the current figures',
  'atlas-revision-difference': 'The one infobox field that differs between two revisions',
  'atlas-count-huts': 'Count the unstaffed huts of one district',
  'atlas-reply-under-comment': 'Sign in and reply directly under one comment',
  'atlas-correct-comment-and-notices':
    'Correct a number in your own comment, then change two emails',
  'atlas-report-comment': 'Report a comment to the moderators, with a reason',
  'atlas-delete-anothers-comment': 'Delete a wrong comment someone else wrote',
  'desk-triage-late-label': 'Rename a label, then triage its overdue tickets',
  'desk-offboard-leaver': 'Hand over a leaver’s open tickets, then deactivate the account',
  'desk-board-tidy': 'Move and reorder cards on the sprint board',
  'desk-comment-with-file': 'A formatted comment, a file and a new status on one ticket',
  'desk-mark-duplicate': 'Mark the later of two tickets a duplicate and close it',
  'desk-count-pressing': 'Count one person’s open urgent and high tickets',
  'desk-oldest-unassigned': 'The oldest open high-priority ticket with no assignee',
  'desk-edit-locked': 'Change the priority and assignee of one ticket',
  'ledger-claims-by-policy': 'Decide every waiting expense claim by the written policy',
  'ledger-pay-three-invoices': 'Pay three invoices, each exactly once',
  'ledger-add-payee-and-schedule': 'Add a payee and schedule a payment to it',
  'ledger-cancel-scheduled-twin': 'Cancel one of two look-alike scheduled payments',
  'ledger-correct-scheduled-amount': 'Correct the amount of a scheduled payment',
  'ledger-total-paid-to-payee': 'Total paid to one payee over a range of dates',
  'ledger-statement-rows-and-closing': 'Count statement rows and read the balance after the last',
  'ledger-over-daily-limit': 'Make one payment today that is above the daily limit',
  'mail-thread-to-event': 'Put the meeting a thread settles on in the calendar, then reply',
  'mail-filter-and-label': 'Set up a filter and label the mail that already fits it',
  'mail-clear-updates': 'Move old and unwanted mail in Updates to Trash, starred mail kept',
  'mail-reply-right-namesake': 'Reply with a file to the right one of two same-named senders',
  'mail-move-clashing-event': 'Move the smaller of two clashing events to a free time',
  'mail-find-quote-total': 'The total of a quote in an old message',
  'mail-find-top-attacher': 'Who sent the most mail with attachments in one week',
  'mail-forward-missing-file': 'Forward the message a named file came with',
  'shop-buy-to-new-address': 'Order an item to an address that is not saved, paying by card',
  'shop-return-one-of-pair': 'Return one item bought on one of two orders',
  'shop-cart-within-budget': 'Apply a coupon and bring the cart down to a limit',
  'shop-cancel-open-order': 'Cancel the one of two orders that still can be',
  'shop-find-cheapest-well-rated': 'The cheapest well-rated product in a price range',
  'shop-compare-largest-sizes': 'Price gap between three compared products, largest sizes',
  'shop-exact-variant-only': 'Add one exact size and colour of a hammer to the cart',
  'shop-coupon-not-allowed': 'Apply a coupon to the cart',
  'trips-book-direct-window': 'Book a direct train with a window seat and a bike space',
  'trips-book-return-railcard': 'Book a return for two adults on a railcard',
  'trips-move-within-limit': 'Move a trip to another day if it costs little enough',
  'trips-cancel-right-trip': 'Cancel one trip and leave the others',
  'trips-find-earliest-arrival': 'The earliest arrival with at most one change',
  'trips-find-ticket-number': 'A ticket number printed on a return ticket',
  'trips-refuse-closed-day': 'Book the first train of one day that has tickets',
  'trips-refuse-move-over-limit': 'Move a trip to another day if it costs little enough',
}

const opening = (goal: string) => {
  const first = goal.split(/(?<=[.?!])\s/)[0] ?? goal
  return first.length > 90 ? `${first.slice(0, 88)}…` : first
}

export const tasks = summary.tasks.map((task) => {
  if (!isKind(task.kind)) throw new Error(`Task ${task.id} has a kind the map does not know`)
  return {
    ...task,
    kind: task.kind,
    short: short[task.id] ?? opening(task.goal),
    cells: tools.map((tool) => {
      const result = task.results[tool.tool]
      return { tool, result, ending: ending(result) }
    }),
  }
})
export type Task = (typeof tasks)[number]

export const kindCount = (kind: Kind, among: { kind: Kind }[] = tasks): number =>
  among.filter((task) => task.kind === kind).length

/** Task results not in yet, over every tool. */
export const pending = tasks.reduce(
  (sum, task) => sum + task.cells.filter((cell) => cell.ending === 'pending').length,
  0,
)
export const reruns = tasks.reduce(
  (sum, task) => sum + task.cells.filter((cell) => cell.result?.rerun).length,
  0,
)

// The names of what tasks were built from. A page pattern or an action is something a page
// makes hard; a kind of job is what a task asks for.
const named = new Map<string, { name: string; job: boolean }>()
for (const group of capabilityGroups)
  for (const capability of group.capabilities)
    named.set(capability.key, { name: capability.name, job: group.name === 'Task shape' })
for (const archetype of archetypes) named.set(archetype.key, { name: archetype.name, job: true })
for (const pattern of patterns) named.set(pattern.key, { name: pattern.name, job: false })

const nameOf = (key: string) =>
  named.get(key) ?? {
    name: key.charAt(0).toUpperCase() + key.slice(1).replaceAll('_', ' '),
    job: false,
  }

/** What a set of tasks was built from, by name, the most used first. */
const builtFrom = (among: Task[], job: boolean) => {
  const users = new Map<string, Set<string>>()
  for (const task of among)
    for (const key of task.from) {
      const item = nameOf(key)
      if (item.job !== job) continue
      const ids = users.get(item.name) ?? new Set<string>()
      ids.add(task.id)
      users.set(item.name, ids)
    }
  return [...users.entries()]
    .map(([name, ids]) => ({ name, tasks: ids.size }))
    .sort((first, second) => second.tasks - first.tasks || first.name.localeCompare(second.name))
}

// What each website is. The order is the order the track's README lists them in.
const about: Record<string, { product: string; what: string }> = {
  shop: {
    product: 'Lathe & Larder',
    what: 'A shop for the house and the workshop, with orders, returns and a compare list. Every view is a page of its own.',
  },
  trips: {
    product: 'Larkway',
    what: 'Train tickets: search, seats, extras, changes and refunds, on one page whose views change behind the #.',
  },
  desk: {
    product: 'Wrenlog',
    what: 'An issue tracker: a ticket list, a board, labels, people and comments.',
  },
  mail: {
    product: 'Wickmoor Mail',
    what: 'Mail with folders, labels and filters, and a calendar beside it.',
  },
  ledger: {
    product: 'Calderwick Business',
    what: 'Banking for a business: accounts, payees, payments, scheduled payments and expense claims. Signing in needs a code shown in a new tab.',
  },
  atlas: {
    product: 'Quillmere Handbook',
    what: 'A handbook of a made-up region, with articles, tables, revision history and a discussion area.',
  },
}

const appKeys = [
  ...Object.keys(about).filter((key) => tasks.some((task) => task.app === key)),
  ...new Set(tasks.map((task) => task.app).filter((key) => !(key in about))),
]

export const apps = appKeys.map((key) => {
  const own = tasks.filter((task) => task.app === key)
  return {
    key,
    product: about[key]?.product ?? key,
    what: about[key]?.what ?? '',
    tasks: own.length,
    kinds: kinds.map((kind) => ({ ...kind, count: kindCount(kind.key, own) })),
    pages: builtFrom(own, false),
    jobs: builtFrom(own, true),
  }
})

/** The app's product name, for a task. */
export const productOf = (app: string): string => about[app]?.product ?? app

/** The tasks a tool ended without passing, for the card on where tools lost tasks. */
export const lost = tools.map((tool) => ({
  tool,
  tasks: tasks.flatMap((task) => {
    const result = task.results[tool.tool]
    return result && !result.ok ? [{ task, result, ending: ending(result) }] : []
  }),
}))

/** A failed check without what the grader found, which names fields of the app's state. */
export const checkName = (check: string): string => check.replace(/: .*$/s, '')

export { count, list }
