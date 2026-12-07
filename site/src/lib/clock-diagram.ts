// The frame clock: Chromium's paints arrive unevenly along the top, the video's
// frames tick evenly along the bottom, and each tick takes the newest paint since
// the last one. Older paints in the same gap are struck out; a tick with no new
// paint holds the last picture. A playhead sweeps across on a loop and each video
// frame lights up as it passes.
import { arrowhead, round, textBlock } from './diagram.js'

const width = 960
const height = 420
const left = 60
const right = 920
const spanMs = 400
const x = (ms: number) => left + ((right - left) * ms) / spanMs

/** A 60 Hz animation for about 90 ms, a still page, a short scroll, then still again. */
const paints = [3, 20, 36, 53, 70, 86, 186, 203, 220, 236]
const ticks = Array.from({ length: 12 }, (_, i) => ((i + 1) * 1000) / 30)

export interface ClockTick {
  readonly ms: number
  /** The paint this tick shows, or undefined when it holds the last one. */
  readonly paint: number | undefined
  readonly skipped: readonly number[]
}

/** What the recorder does at each tick: the newest paint since the last tick, or hold. */
export function clockTicks(): ClockTick[] {
  let previous = 0
  return ticks.map((ms) => {
    const since = paints.filter((paint) => paint > previous && paint <= ms)
    previous = ms
    return { ms, paint: since.at(-1), skipped: since.slice(0, -1) }
  })
}

export function renderClock(): string {
  const parts: string[] = []
  let order = 0
  const group = (markup: string) =>
    parts.push(`<g class="dg-node" style="--i:${order++}">${markup}</g>`)

  const paintY = 96
  const tickY = 280
  const decided = clockTicks()
  const skipped = new Set(decided.flatMap((tick) => tick.skipped))

  group(
    textBlock(
      left - 20,
      26,
      ['Chromium paints only when something changes'],
      18,
      'dg-label',
      'start',
    ) +
      `<path class="dg-wire is-axis" d="M${left - 20} ${paintY} H${right + 20}"/>` +
      textBlock(x(48), paintY - 34, ['an animation'], 15, 'dg-detail') +
      textBlock(x(136), paintY - 34, ['nothing moves'], 15, 'dg-detail') +
      textBlock(x(211), paintY - 34, ['a scroll'], 15, 'dg-detail') +
      textBlock(x(320), paintY - 34, ['still again'], 15, 'dg-detail'),
  )

  // The paints, each a small frame on the time line.
  for (const paint of paints) {
    const px = x(paint)
    const gone = skipped.has(paint)
    group(
      `<rect class="dg-paint${gone ? ' is-skipped' : ''}" x="${round(px - 10)}" y="${paintY - 8}" width="20" height="16" rx="4"/>` +
        (gone
          ? `<path class="dg-strike" d="M${round(px - 14)} ${paintY + 11} L${round(px + 14)} ${paintY - 11}"/>`
          : ''),
    )
  }

  // The ticks, evenly spaced, each with the paint it took.
  group(
    `<path class="dg-wire is-axis" d="M${left - 20} ${tickY} H${right + 20}"/>` +
      textBlock(
        left - 20,
        tickY + 52,
        ['The video takes one frame every 33 ms (30 fps): 12 frames in 400 ms'],
        18,
        'dg-label',
        'start',
      ),
  )
  const box = { w: 52, h: 38 }
  decided.forEach((tick) => {
    const tx = x(tick.ms)
    const top = tickY - box.h / 2
    const fresh = tick.paint !== undefined
    let markup = `<rect class="dg-frame${fresh ? ' is-new' : ''}" x="${round(tx - box.w / 2)}" y="${top}" width="${box.w}" height="${box.h}" rx="7"/>${textBlock(tx, tickY, [fresh ? 'new' : 'held'], 14, fresh ? 'dg-label' : 'dg-detail')}`
    if (tick.paint !== undefined) {
      const sx = x(tick.paint)
      const sy = paintY + 12
      const ey = top - 8
      markup += `<path class="dg-wire" d="M${round(sx)} ${sy} L${round(tx)} ${ey}"/>${arrowhead(tx, ey, Math.atan2(ey - sy, tx - sx), 9)}`
    }
    // Lights up as the playhead passes; it crosses in the first 84% of the loop, then rests.
    const at = Number(((0.84 * tick.ms) / spanMs).toFixed(4))
    markup += `<rect class="dg-flash" x="${round(tx - box.w / 2 - 5)}" y="${top - 5}" width="${box.w + 10}" height="${box.h + 10}" rx="10" opacity="0"><animate attributeName="opacity" dur="6s" repeatCount="indefinite" values="0;0;1;0;0" keyTimes="0;${Number(Math.max(0, at - 0.01).toFixed(4))};${at};${Number(Math.min(1, at + 0.06).toFixed(4))};1"/></rect>`
    group(markup)
  })

  // Legend.
  const legendY = 388
  const legend: [string, string][] = [
    ['new: the newest paint', 'dg-frame is-new'],
    ['held: the same picture again', 'dg-frame'],
    ['skipped: a newer paint replaced it', 'dg-paint is-skipped'],
  ]
  group(
    legend
      .map(([label, className], i) => {
        const lx = left - 20 + i * 300
        const strike =
          i === 2
            ? `<path class="dg-strike" d="M${lx - 3} ${legendY + 10} L${lx + 23} ${legendY - 10}"/>`
            : ''
        return `<rect class="${className}" x="${lx}" y="${legendY - 8}" width="20" height="16" rx="4"/>${strike}${textBlock(lx + 32, legendY, [label], 15, 'dg-detail', 'start')}`
      })
      .join(''),
  )

  // The playhead.
  parts.push(
    `<line class="dg-playhead" x1="${left}" y1="${paintY - 24}" x2="${left}" y2="${tickY + 26}"><animate attributeName="x1" dur="6s" repeatCount="indefinite" values="${left};${right};${right}" keyTimes="0;0.84;1"/><animate attributeName="x2" dur="6s" repeatCount="indefinite" values="${left};${right};${right}" keyTimes="0;0.84;1"/></line>`,
  )

  return `<svg class="dg" viewBox="0 0 ${width} ${height}" role="img" aria-label="Chromium paints arrive unevenly: a burst during an animation, none while the page is still, a few during a scroll. The video takes a frame every 33 ms: the newest paint since the last frame, marked new, or the same picture again, marked held. Paints that a newer one replaced before the next frame are skipped.">${parts.join('')}</svg>`
}
