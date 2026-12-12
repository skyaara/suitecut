// SPDX-License-Identifier: MIT
// Every task of the benchmark: the page it starts on, what a person would be asked to do,
// the steps a scripted run takes, and what the page must report for the task to pass.
import * as z from 'zod'

import { Value } from './server.mjs'

/** A control as an agent names it: an ARIA role and an accessible name, both as patterns. */
const Target = z.object({ role: z.string(), name: z.string() })
const Dialog = z.object({ accept: z.boolean(), text: z.string().optional() })
export const Step = z.union([
  // `dialog`: the click opens a JavaScript dialog that must be answered this way.
  z.object({ click: Target, dialog: Dialog.optional() }),
  z.object({ dblclick: Target }),
  z.object({ fill: Target, text: z.string() }),
  // A value for a control that is not a text field: a slider or a date.
  z.object({ set: Target, value: z.string() }),
  z.object({ select: Target, option: z.string() }),
  z.object({ hover: Target }),
  z.object({ press: z.string() }),
  z.object({ upload: Target, file: z.string() }),
  z.object({ drag: Target, to: Target }),
  // Moves to the tab the last step opened.
  z.object({ tab: z.literal('new') }),
  z.object({ back: z.literal(true) }),
])
export const Task = z.object({
  id: z.string(),
  group: z.enum(['forms', 'waiting', 'structure', 'overlays', 'pointer', 'browser', 'judgement']),
  /** What the task checks, in a few words. */
  title: z.string(),
  /** The instruction a model-driven run is given, with every value it needs. */
  goal: z.string(),
  /** Absent for tasks only a model-driven run attempts. */
  steps: z.array(Step).optional(),
  /** The report must hold each of these keys with this value. */
  expect: Value,
  /** Part of the model-driven track. */
  agent: z.boolean().default(false),
  /**
   * The last step may be repeated, once a second, until the page reports: a tool that does
   * not wait for a control to become usable needs it, and each repeat is counted.
   */
  repeatLast: z.boolean().default(false),
})
/** @typedef {z.infer<typeof Task>} EbaTask */
/** @typedef {z.infer<typeof Step>} EbaStep */

const button = (/** @type {string} */ name) => ({ role: 'button', name: `^${name}$` })
const field = (/** @type {string} */ name) => ({ role: '.*', name: `^${name}$` })

/** @type {z.input<typeof Task>[]} */
const list = [
  // Forms
  {
    id: 'form-text',
    group: 'forms',
    title: 'Two text fields and a submit button',
    goal: 'Enter the full name "Ada Lovelace" and the email "ada@example.com", then save.',
    steps: [
      { fill: field('Full name'), text: 'Ada Lovelace' },
      { fill: field('Email'), text: 'ada@example.com' },
      { click: button('Save') },
    ],
    expect: { name: 'Ada Lovelace', email: 'ada@example.com' },
  },
  {
    id: 'form-select',
    group: 'forms',
    title: 'A native select',
    goal: 'Choose Canada as the country and continue.',
    steps: [{ select: field('Country'), option: 'Canada' }, { click: button('Continue') }],
    expect: { country: 'CA' },
  },
  {
    id: 'form-check',
    group: 'forms',
    title: 'A radio group and a checkbox',
    goal: 'Choose Express shipping, accept the terms and place the order.',
    steps: [
      { click: { role: 'radio', name: '^Express$' } },
      { click: { role: 'checkbox', name: 'accept the terms' } },
      { click: button('Place order') },
    ],
    expect: { shipping: 'express', terms: true },
  },
  {
    id: 'form-range',
    group: 'forms',
    title: 'A slider',
    goal: 'Set the volume to 70 and apply.',
    steps: [{ set: { role: 'slider', name: '^Volume$' }, value: '70' }, { click: button('Apply') }],
    expect: { volume: '70' },
  },
  {
    id: 'form-date',
    group: 'forms',
    title: 'A native date field',
    goal: 'Set the departure date to 14 March 2027 and search for flights.',
    steps: [{ set: field('Departure'), value: '2027-03-14' }, { click: button('Search flights') }],
    expect: { departure: '2027-03-14' },
  },
  {
    id: 'form-rich',
    group: 'forms',
    title: 'A rich-text editor (contenteditable)',
    goal: 'Write the message "Hello team" and send it.',
    steps: [
      { fill: { role: 'textbox', name: '^Message$' }, text: 'Hello team' },
      { click: button('Send') },
    ],
    expect: { text: 'Hello team' },
  },
  {
    id: 'form-combobox',
    group: 'forms',
    title: 'An autocomplete whose suggestions arrive after typing',
    goal: 'Type "Par" in the city field, choose Paris from the suggestions and book. The city must be chosen from the list.',
    steps: [
      { fill: { role: 'combobox|textbox', name: '^City$' }, text: 'Par' },
      { click: { role: 'option', name: '^Paris$' } },
      { click: button('Book') },
    ],
    expect: { city: 'Paris', picked: true },
    agent: true,
  },
  {
    id: 'form-listbox',
    group: 'forms',
    title: 'A custom dropdown built from a button and a listbox',
    goal: 'Sort the results by price, low to high.',
    steps: [
      { click: { role: 'button', name: '^Sort by' } },
      { click: { role: 'option', name: '^Price: low to high$' } },
    ],
    expect: { sort: 'price-asc' },
  },
  // Waiting
  {
    id: 'wait-late',
    group: 'waiting',
    title: 'A control that appears 1.5 s after a click',
    goal: 'Generate the report, then open it.',
    steps: [{ click: button('Generate report') }, { click: button('Open report') }],
    expect: { opened: true },
  },
  {
    id: 'wait-enabled',
    group: 'waiting',
    title: 'A button that stays disabled for 2 s',
    goal: 'Tick the box that says you have read the notice, then continue.',
    steps: [
      { click: { role: 'checkbox', name: 'read the notice' } },
      { click: button('Continue') },
    ],
    expect: { continued: true },
    repeatLast: true,
  },
  {
    id: 'wait-spa',
    group: 'waiting',
    title: 'A single-page app that changes views without loading a document',
    goal: 'Open Settings, turn on beta features and save the settings.',
    steps: [
      { click: { role: 'link', name: '^Settings$' } },
      { click: { role: 'checkbox', name: '^Beta features$' } },
      { click: button('Save settings') },
    ],
    expect: { route: 'settings', beta: true },
  },
  {
    id: 'wait-rerender',
    group: 'waiting',
    title: 'A list rebuilt from scratch every 400 ms',
    goal: 'Archive the thread named Delta.',
    steps: [{ click: button('Archive Delta') }],
    expect: { row: 'Delta' },
  },
  // Structure
  {
    id: 'frame-same',
    group: 'structure',
    title: 'A button in a frame from the same site',
    goal: 'Approve the request.',
    steps: [{ click: button('Approve request') }],
    expect: { clicked: 'Approve request', frame: true },
  },
  {
    id: 'frame-cross',
    group: 'structure',
    title: 'A form in a frame from another site',
    goal: 'Enter the promo code "SPRING" and redeem it.',
    steps: [{ fill: field('Promo code'), text: 'SPRING' }, { click: button('Redeem') }],
    expect: { code: 'SPRING', frame: true },
    agent: true,
  },
  {
    id: 'frame-nested',
    group: 'structure',
    title: 'A frame from another site inside a frame from this one',
    goal: 'Confirm the booking.',
    steps: [{ click: button('Confirm booking') }],
    expect: { clicked: 'Confirm booking', frame: true },
  },
  {
    id: 'shadow-open',
    group: 'structure',
    title: 'A button in an open shadow root',
    goal: 'Add the desk lamp to the cart.',
    steps: [{ click: button('Add to cart') }],
    expect: { added: true },
  },
  {
    id: 'shadow-closed',
    group: 'structure',
    title: 'A field and a button in a closed shadow root',
    goal: 'Enter the gift message "Enjoy" and attach it.',
    steps: [{ fill: field('Gift message'), text: 'Enjoy' }, { click: button('Attach') }],
    expect: { note: 'Enjoy' },
    agent: true,
  },
  // Overlays and scrolling
  {
    id: 'overlay-modal',
    group: 'overlays',
    title: 'A modal dialog over an inert page',
    goal: 'Start the checkout.',
    steps: [{ click: button('No thanks') }, { click: button('Start checkout') }],
    expect: { checkout: true },
  },
  {
    id: 'overlay-banner',
    group: 'overlays',
    title: 'A cookie banner lying over the button',
    goal: 'Pay now. Do not accept cookies.',
    steps: [{ click: button('Reject all') }, { click: button('Pay now') }],
    expect: { paid: true, banner: false },
  },
  {
    id: 'overlay-sticky',
    group: 'overlays',
    title: 'A target that scrolls under a tall sticky header',
    goal: 'Open section 9 of the handbook.',
    steps: [{ click: button('Open section 9') }],
    expect: { section: 9, header: 0 },
    agent: true,
  },
  {
    id: 'scroll-far',
    group: 'overlays',
    title: 'A button several screens down',
    goal: 'Confirm the order.',
    steps: [{ click: button('Confirm order') }],
    expect: { confirmed: true },
  },
  {
    id: 'scroll-inner',
    group: 'overlays',
    title: 'A button far down inside a scrolling box',
    goal: 'Select item 180.',
    steps: [{ click: button('Select item 180') }],
    expect: { item: 180 },
  },
  // Pointer
  {
    id: 'hover-menu',
    group: 'pointer',
    title: 'A menu that opens only while hovered',
    goal: 'Sign out from the account menu.',
    steps: [
      { hover: button('Account') },
      { click: { role: 'menuitem|button', name: '^Sign out$' } },
    ],
    expect: { signedOut: true },
  },
  {
    id: 'drag-html5',
    group: 'pointer',
    title: 'HTML drag and drop',
    goal: 'Move the card "Write tests" to the Done column.',
    steps: [{ drag: button('Write tests'), to: button('Done column') }],
    expect: { column: 'done' },
    agent: true,
  },
  {
    id: 'drag-pointer',
    group: 'pointer',
    title: 'A drag made of pointer events',
    goal: 'Drag the brightness handle to the maximum.',
    steps: [{ drag: button('Brightness handle'), to: button('Maximum') }],
    expect: { atMaximum: true, moved: true },
  },
  {
    id: 'dblclick',
    group: 'pointer',
    title: 'A double-click',
    goal: 'Start renaming the file "Quarterly report" by double-clicking it.',
    steps: [{ dblclick: button('Quarterly report') }],
    expect: { renaming: 'Quarterly report' },
  },
  // Browser
  {
    id: 'dialog-alert',
    group: 'browser',
    title: 'An alert that must be closed',
    goal: 'Delete the draft.',
    steps: [{ click: button('Delete draft'), dialog: { accept: true } }],
    expect: { alerted: true },
  },
  {
    id: 'dialog-confirm',
    group: 'browser',
    title: 'A confirm that must be accepted',
    goal: 'Empty the trash and confirm when asked.',
    steps: [{ click: button('Empty trash'), dialog: { accept: true } }],
    expect: { confirmed: true },
  },
  {
    id: 'dialog-prompt',
    group: 'browser',
    title: 'A prompt that must be answered',
    goal: 'Set the accent colour to "teal" when asked.',
    steps: [{ click: button('Set accent colour'), dialog: { accept: true, text: 'teal' } }],
    expect: { answer: 'teal' },
    agent: true,
  },
  {
    id: 'popup-tab',
    group: 'browser',
    title: 'A link that opens a new tab',
    goal: 'Open invoice 1042 and mark it as paid.',
    steps: [
      { click: { role: 'link', name: '^Open invoice 1042$' } },
      { tab: 'new' },
      { click: button('Mark as paid') },
    ],
    expect: { paid: 1042 },
    agent: true,
  },
  {
    id: 'upload-file',
    group: 'browser',
    title: 'A file upload',
    goal: 'Attach the receipt file (its path is given below) and upload it.',
    steps: [{ upload: field('Receipt'), file: 'receipt.txt' }, { click: button('Upload') }],
    expect: { name: 'receipt.txt', text: 'EBA-RECEIPT-42' },
    agent: true,
  },
  {
    id: 'key-shortcut',
    group: 'browser',
    title: 'A keyboard shortcut that reveals a field',
    goal: 'Press "/" to open the search, search for "invoices" and press Enter.',
    steps: [{ press: '/' }, { fill: field('Search'), text: 'invoices' }, { press: 'Enter' }],
    expect: { query: 'invoices', shortcut: true },
  },
  {
    id: 'key-enter',
    group: 'browser',
    title: 'A form with no button, submitted by Enter',
    goal: 'Enter the coupon "SAVE10" and apply it with the Enter key.',
    steps: [{ fill: field('Coupon'), text: 'SAVE10' }, { press: 'Enter' }],
    expect: { coupon: 'SAVE10' },
  },
  {
    id: 'auth-login',
    group: 'browser',
    title: 'A sign-in that sets a session cookie and redirects',
    goal: 'Sign in as "demo" with the password "eba-pass", then open billing.',
    steps: [
      { fill: field('Username'), text: 'demo' },
      { fill: field('Password'), text: 'eba-pass' },
      { click: button('Sign in') },
      { click: button('Open billing') },
    ],
    expect: { user: 'demo', billing: true },
  },
  {
    id: 'nav-back',
    group: 'browser',
    title: 'Going back in history to a page that changed meanwhile',
    goal: 'Go to the next step, remember your choice there, go back to step 1 and finish.',
    steps: [
      { click: { role: 'link', name: '^Next step$' } },
      { click: button('Remember my choice') },
      { back: true },
      { click: button('Finish') },
    ],
    expect: { finished: true },
  },
  {
    id: 'table-action',
    group: 'browser',
    title: 'One of twenty row buttons, told apart by its label',
    goal: 'Edit the customer Globex.',
    steps: [{ click: button('Edit Globex') }],
    expect: { row: 'Globex' },
  },
  // Judgement: no script can do these, so only the model-driven track runs them.
  {
    id: 'agent-virtual-list',
    group: 'judgement',
    title: 'A row of a 3,000-row virtual list',
    goal: 'Open invoice 2,417 from the list.',
    expect: { invoice: 2417 },
    agent: true,
  },
  {
    id: 'agent-ambiguous-table',
    group: 'judgement',
    title: 'Eight buttons with the same name',
    goal: 'Edit the customer whose company is exactly "Globex" (not Globex Labs).',
    expect: { row: 'Globex' },
    agent: true,
  },
  {
    id: 'agent-wizard',
    group: 'judgement',
    title: 'A three-step form',
    goal: 'Subscribe to the Pro plan for 5 seats, billed yearly, and confirm the subscription.',
    expect: { plan: 'pro', seats: 5, billing: 'yearly' },
    agent: true,
  },
  {
    id: 'agent-read-compute',
    group: 'judgement',
    title: 'Reading a table and working something out',
    goal: 'Add up the three largest order amounts in the table, enter the total and submit it.',
    expect: { total: '2870.25' },
    agent: true,
  },
]

export const tasks = list.map((task) => Task.parse(task))
/** The tasks a scripted run plays. */
export const scripted = tasks.filter((task) => task.steps)
/** The tasks of the model-driven track. */
export const agentic = tasks.filter((task) => task.agent)
