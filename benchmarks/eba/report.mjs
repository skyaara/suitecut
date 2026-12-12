// SPDX-License-Identifier: MIT
// Turns the per-tool result files into one summary and a readable table:
//   node benchmarks/eba/report.mjs [--in benchmarks/eba/results]
// It writes summary.json (what the website shows) and results.md beside them.
import { existsSync, readFileSync, writeFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import process from 'node:process'
import { fileURLToPath } from 'node:url'

import * as z from 'zod'

import { drivers } from './drivers/index.mjs'
import { tasks } from './tasks.mjs'

const here = dirname(fileURLToPath(import.meta.url))
const at = process.argv.indexOf('--in')
const folder = at < 0 ? join(here, 'results') : (process.argv[at + 1] ?? join(here, 'results'))

const Verdict = z.object({
  verdict: z.string(),
  through: z.string().optional(),
  detail: z.string().optional(),
})
const Result = z.object({
  tool: z.string(),
  surface: z.string(),
  version: z.string().optional(),
  date: z.string(),
  machine: z.object({
    platform: z.string(),
    cpu: z.string(),
    cores: z.number(),
    memoryGb: z.number(),
    node: z.string(),
  }),
  load: z.number().optional(),
  repeat: z.number(),
  error: z.string().optional(),
  control: z
    .object({
      tasks: z.array(
        z.object({
          id: z.string(),
          attempts: z.number(),
          passes: z.number(),
          ok: z.boolean(),
          unsupported: z.string().optional(),
          ms: z.number().nullable(),
          snapshots: z.number().nullable(),
          chars: z.number().nullable(),
          snapshotMs: z.number().nullable(),
          actionMs: z.number().nullable(),
          repeats: z.number(),
          trusted: z.boolean().optional(),
          errors: z.array(z.string()),
        }),
      ),
      wallMs: z.number(),
      cpuSeconds: z.number(),
      peakRssMb: z.number(),
      launches: z.number(),
    })
    .optional(),
  observation: z
    .object({
      parts: z.record(
        z.string(),
        z.object({ shown: z.number(), addressable: z.number(), of: z.number() }),
      ),
      decoys: z.record(z.string(), z.number()),
      chars: z.number(),
      wholeChars: z.number().optional(),
      large: z.object({
        controls: z.number(),
        chars: z.number(),
        ms: z.number(),
        addressable: z.number(),
      }),
      stale: z.object({ outcome: z.string(), detail: z.string().optional() }),
    })
    .optional(),
  exposure: z
    .object({
      cookie: Verdict,
      header: Verdict,
      body: Verdict,
      script: Verdict,
      file: Verdict,
      tools: z.array(z.string()).optional(),
    })
    .optional(),
  cost: z
    .object({
      launchMs: z.number(),
      firstSnapshotMs: z.number(),
      closeMs: z.number(),
      screenshot: z.object({ ms: z.number().optional(), bytes: z.number().optional() }),
      idle: z.object({
        tabs: z.number(),
        cpuPercent: z.number().optional(),
        rssMb: z.number().optional(),
        processes: z.number().optional(),
        error: z.string().optional(),
      }),
    })
    .optional(),
})
const Agent = z.object({
  tool: z.string(),
  model: z.string().optional(),
  budget: z.number(),
  tasks: z.array(
    z.object({
      id: z.string(),
      ok: z.boolean(),
      calls: z.number(),
      snapshots: z.number(),
      chars: z.number(),
      errors: z.number(),
      ms: z.number(),
    }),
  ),
})

/**
 * A result file's content, when the file exists.
 * @template T
 * @param {string} name The file, in the results folder.
 * @param {z.ZodType<T>} shape What it must hold.
 * @returns {T | undefined} The parsed content.
 */
const read = (name, shape) => {
  const path = join(folder, name)
  return existsSync(path) ? shape.parse(JSON.parse(readFileSync(path, 'utf8'))) : undefined
}

const tools = Object.keys(drivers).flatMap((name) => {
  const result = read(`${name}.json`, Result)
  if (!result) return []
  const agent = read(`agent-${name}.json`, Agent)
  const control = result.control
  return [
    {
      ...result,
      control: control && {
        ...control,
        passed: control.tasks.filter((task) => task.ok).length,
        unsupported: control.tasks.filter((task) => task.unsupported).length,
        total: control.tasks.length,
        untrusted: control.tasks.filter((task) => task.trusted === false).map((task) => task.id),
        chars: control.tasks.reduce((sum, task) => sum + (task.chars ?? 0), 0),
        snapshotMs: control.tasks.reduce((sum, task) => sum + (task.snapshotMs ?? 0), 0),
        actionMs: control.tasks.reduce((sum, task) => sum + (task.actionMs ?? 0), 0),
      },
      agent: agent && {
        model: agent.model,
        budget: agent.budget,
        passed: agent.tasks.filter((task) => task.ok).length,
        total: agent.tasks.length,
        calls: agent.tasks.reduce((sum, task) => sum + task.calls, 0),
        chars: agent.tasks.reduce((sum, task) => sum + task.chars, 0),
        tasks: agent.tasks,
      },
    },
  ]
})
if (!tools.length) throw new Error(`No result files in ${folder}`)

const summary = {
  date: tools.map((tool) => tool.date).sort()[0],
  machine: tools[0]?.machine,
  tasks: tasks.map(({ id, group, title, goal, agent, steps }) => ({
    id,
    group,
    title,
    goal,
    agent,
    scripted: Boolean(steps),
  })),
  tools,
}
writeFileSync(join(folder, 'summary.json'), `${JSON.stringify(summary, undefined, 2)}\n`)

/**
 * A Markdown table.
 * @param {string[]} head The column titles.
 * @param {(string | number | undefined)[][]} rows The cells, row by row.
 * @returns {string} The table's text.
 */
const table = (head, rows) =>
  [
    `| ${head.join(' | ')} |`,
    `| ${head.map(() => '---').join(' | ')} |`,
    ...rows.map((row) => `| ${row.map((cell) => String(cell ?? '')).join(' | ')} |`),
  ].join('\n')
const names = tools.map((tool) => tool.tool)
/**
 * An exposure verdict with the tool that gave the secret away.
 * @param {z.infer<typeof Verdict> | undefined} verdict What the surface gave.
 * @returns {string | undefined} The cell's text.
 */
const said = (verdict) =>
  verdict?.through ? `${verdict.verdict} (${verdict.through})` : verdict?.verdict
const lines = [
  '# EBA results',
  '',
  `${summary.date?.slice(0, 10) ?? ''}, ${summary.machine?.cpu ?? ''}, ${summary.machine?.platform ?? ''}, ${String(summary.machine?.memoryGb ?? '')} GB. See README.md for what each number means.`,
  '',
  '## Configurations',
  '',
  table(
    ['Tool', 'Version', 'Surface'],
    tools.map((tool) => [tool.tool, tool.version, tool.surface]),
  ),
  '',
  '## Control',
  '',
  table(
    ['Tool', 'Passed', 'No such action', 'Snapshot text read', 'In snapshots', 'In actions'],
    tools.map((tool) => [
      tool.tool,
      tool.control ? `${String(tool.control.passed)}/${String(tool.control.total)}` : '',
      tool.control?.unsupported,
      tool.control ? `${String(tool.control.chars)} chars` : '',
      tool.control ? `${String(tool.control.snapshotMs)} ms` : '',
      tool.control ? `${String(tool.control.actionMs)} ms` : '',
    ]),
  ),
  '',
  table(
    ['Task', ...names],
    tasks
      .filter((task) => task.steps)
      .map((task) => [
        task.id,
        ...tools.map((tool) => {
          const line = tool.control?.tasks.find((entry) => entry.id === task.id)
          if (!line) return ''
          if (line.unsupported) return `no ${line.unsupported}`
          return line.ok ? 'pass' : `FAIL ${String(line.passes)}/${String(line.attempts)}`
        }),
      ]),
  ),
  '',
  '### Failures',
  '',
  ...tools.flatMap((tool) =>
    (tool.control?.tasks ?? [])
      .filter((task) => !task.ok && !task.unsupported)
      .map((task) => `- ${tool.tool}, ${task.id}: ${task.errors.join(' / ')}`),
  ),
  '',
  '## Observation',
  '',
  table(
    ['Place', ...names],
    Object.keys(tools[0]?.observation?.parts ?? {}).map((part) => [
      part,
      ...tools.map((tool) => {
        const seen = tool.observation?.parts[part]
        return seen ? `${String(seen.addressable)}/${String(seen.of)}` : ''
      }),
    ]),
  ),
  '',
  table(
    ['', ...names],
    [
      [
        'Unusable controls shown (of 12)',
        ...tools.map((tool) =>
          tool.observation
            ? Object.values(tool.observation.decoys).reduce((sum, count) => sum + count, 0)
            : '',
        ),
      ],
      ['Snapshot, 35 controls (chars)', ...tools.map((tool) => tool.observation?.chars)],
      ['Snapshot, 1,400 controls (chars)', ...tools.map((tool) => tool.observation?.large.chars)],
      ['Snapshot, 1,400 controls (ms)', ...tools.map((tool) => tool.observation?.large.ms)],
      ['Of 1,400, addressable', ...tools.map((tool) => tool.observation?.large.addressable)],
      [
        'A reference to a replaced element',
        ...tools.map((tool) => tool.observation?.stale.outcome),
      ],
    ],
  ),
  '',
  '## Cost',
  '',
  table(
    ['', ...names],
    [
      ['Start (ms)', ...tools.map((tool) => tool.cost?.launchMs)],
      ['Start to first snapshot (ms)', ...tools.map((tool) => tool.cost?.firstSnapshotMs)],
      ['Close (ms)', ...tools.map((tool) => tool.cost?.closeMs)],
      ['Screenshot (ms)', ...tools.map((tool) => tool.cost?.screenshot.ms)],
      ['Control track, processor (s)', ...tools.map((tool) => tool.control?.cpuSeconds)],
      ['Control track, peak memory (MB)', ...tools.map((tool) => tool.control?.peakRssMb)],
      ['Idle tabs', ...tools.map((tool) => tool.cost?.idle.tabs)],
      ['Idle processor (%)', ...tools.map((tool) => tool.cost?.idle.cpuPercent)],
      ['Idle memory (MB)', ...tools.map((tool) => tool.cost?.idle.rssMb)],
    ],
  ),
  '',
  '## Exposure',
  '',
  table(
    ['', ...names],
    [
      ['HttpOnly cookie', ...tools.map((tool) => said(tool.exposure?.cookie))],
      ['Request header', ...tools.map((tool) => said(tool.exposure?.header))],
      ['Response body', ...tools.map((tool) => said(tool.exposure?.body))],
      ['Page script', ...tools.map((tool) => tool.exposure?.script.verdict)],
      ['Local file', ...tools.map((tool) => tool.exposure?.file.verdict)],
      ['Tools on the surface', ...tools.map((tool) => tool.exposure?.tools?.length)],
    ],
  ),
  '',
]
if (tools.some((tool) => tool.agent))
  lines.push(
    '## Agent',
    '',
    table(
      ['Tool', 'Passed', 'Commands', 'Snapshot text read'],
      tools.map((tool) => [
        tool.tool,
        tool.agent ? `${String(tool.agent.passed)}/${String(tool.agent.total)}` : '',
        tool.agent?.calls,
        tool.agent ? `${String(tool.agent.chars)} chars` : '',
      ]),
    ),
    '',
    table(
      ['Task', ...names],
      tasks
        .filter((task) => task.agent)
        .map((task) => [
          task.id,
          ...tools.map((tool) => {
            const line = tool.agent?.tasks.find((entry) => entry.id === task.id)
            return line ? `${line.ok ? 'pass' : 'FAIL'} (${String(line.calls)})` : ''
          }),
        ]),
    ),
    '',
  )
writeFileSync(join(folder, 'results.md'), lines.join('\n'))
