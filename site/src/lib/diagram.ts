// Architecture diagrams as static SVG: rounded boxes, straight or gently curved
// wires and arrowheads. The stylesheet draws them in once they are in view and
// sends a pulse along each wire, from the sources onwards.

export type Fill = 'ink' | 'accent' | 'blue' | 'grey' | 'plain'

export interface DiagramNode {
  readonly id: string
  readonly x: number
  readonly y: number
  readonly w: number
  readonly h: number
  readonly label: string
  /** A smaller second line under the label. */
  readonly detail?: string
  readonly fill?: Fill
  /** `window` adds a title bar, `round` is a pill, `badge` a numbered circle. */
  readonly shape?: 'box' | 'round' | 'window' | 'badge'
}

export interface DiagramEdge {
  readonly from: string
  readonly to: string
  readonly label?: string
  /** Bends the wire sideways by this many units; negative bends the other way. */
  readonly bend?: number
  readonly dashed?: boolean
  /** Arrowheads at both ends. */
  readonly both?: boolean
  /** What travels along it: frames by default. */
  readonly carries?: 'frame' | 'sound' | 'command'
}

export interface DiagramText {
  readonly x: number
  readonly y: number
  readonly text: string
  readonly size?: number
  readonly anchor?: 'start' | 'middle' | 'end'
}

export interface Diagram {
  readonly width: number
  readonly height: number
  /** What the diagram shows, for screen readers. */
  readonly title: string
  readonly nodes: readonly DiagramNode[]
  readonly edges?: readonly DiagramEdge[]
  readonly texts?: readonly DiagramText[]
}

export const round = (value: number) => Math.round(value * 10) / 10
const point = (x: number, y: number) => `${round(x)} ${round(y)}`

export function escape(text: string) {
  return text.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;')
}

export function textBlock(
  x: number,
  y: number,
  lines: readonly string[],
  size: number,
  className: string,
  anchor = 'middle',
) {
  const height = size * 1.3
  const top = y - ((lines.length - 1) * height) / 2
  return lines
    .map(
      (text, i) =>
        `<text class="${className}" x="${round(x)}" y="${round(top + i * height)}" font-size="${size}" text-anchor="${anchor}" dominant-baseline="central">${escape(text)}</text>`,
    )
    .join('')
}

/** A filled triangle whose tip is at (x, y), pointing along `angle`. */
export function arrowhead(x: number, y: number, angle: number, size = 11) {
  const back = (side: number) =>
    point(x - Math.cos(angle + side * 0.42) * size, y - Math.sin(angle + side * 0.42) * size)
  return `<path class="dg-head" d="M${point(x, y)} L${back(1)} L${back(-1)} Z"/>`
}

/** Where a line from a node's centre towards (tx, ty) leaves the node, plus a gap. */
function exit(node: DiagramNode, tx: number, ty: number, gap = 8) {
  const cx = node.x + node.w / 2
  const cy = node.y + node.h / 2
  const dx = tx - cx
  const dy = ty - cy
  const length = Math.hypot(dx, dy) || 1
  const scale = Math.min(Math.abs(node.w / 2 / (dx || 1e-9)), Math.abs(node.h / 2 / (dy || 1e-9)))
  return [cx + dx * scale + (dx / length) * gap, cy + dy * scale + (dy / length) * gap] as const
}

/** How many wires lie between each node and the start of the diagram, on the longest path. */
function depths(diagram: Diagram) {
  const depth = new Map(diagram.nodes.map((node) => [node.id, 0]))
  // At most one pass per node, so a loop in the wires can't run forever.
  let passes = diagram.nodes.length
  let changed = true
  while (changed && passes-- > 0) {
    changed = false
    for (const edge of diagram.edges ?? []) {
      const next = (depth.get(edge.from) ?? 0) + 1
      if (next > (depth.get(edge.to) ?? 0)) {
        depth.set(edge.to, next)
        changed = true
      }
    }
  }
  return depth
}

function node(item: DiagramNode, order: number) {
  const { x, y, w, h } = item
  const shape = item.shape ?? 'box'
  const parts = [
    `<g class="dg-node dg-${item.fill ?? 'plain'} dg-${shape}" data-node="${item.id}" style="--i:${order}">`,
    `<rect class="dg-hit" x="${round(x)}" y="${round(y)}" width="${round(w)}" height="${round(h)}"/>`,
  ]
  if (shape === 'badge') {
    parts.push(
      `<circle class="dg-shape" cx="${round(x + w / 2)}" cy="${round(y + h / 2)}" r="${round(Math.min(w, h) / 2 - 3)}"/>`,
      textBlock(x + w / 2, y + h / 2, [item.label], 17, 'dg-label'),
      '</g>',
    )
    return parts.join('')
  }
  const radius = shape === 'round' ? h / 2 : 14
  parts.push(
    `<rect class="dg-shape" x="${round(x)}" y="${round(y)}" width="${round(w)}" height="${round(h)}" rx="${round(radius)}"/>`,
  )
  let top = y
  if (shape === 'window') {
    top = y + 30
    parts.push(`<path class="dg-bar" d="M${point(x, top)} H${round(x + w)}"/>`)
    for (let i = 0; i < 3; i++)
      parts.push(
        `<circle class="dg-dot" cx="${round(x + 18 + i * 14)}" cy="${round(y + 15)}" r="4"/>`,
      )
  }
  const centre = top + (y + h - top) / 2
  const labels = item.label.split('\n')
  const details = item.detail?.split('\n') ?? []
  const labelSize = 21
  const detailSize = 16
  const labelHeight = labels.length * labelSize * 1.3
  const detailHeight = details.length ? 4 + details.length * detailSize * 1.3 : 0
  const start = centre - (labelHeight + detailHeight) / 2
  parts.push(textBlock(x + w / 2, start + labelHeight / 2, labels, labelSize, 'dg-label'))
  if (details.length)
    parts.push(
      textBlock(
        x + w / 2,
        start + labelHeight + 4 + (details.length * detailSize * 1.3) / 2,
        details,
        detailSize,
        'dg-detail',
      ),
    )
  parts.push('</g>')
  return parts.join('')
}

/** Renders a diagram to an SVG string. */
export function renderDiagram(diagram: Diagram): string {
  const byId = new Map(diagram.nodes.map((item) => [item.id, item]))
  const depth = depths(diagram)
  const wires: string[] = []
  let order = 0
  const nodes = diagram.nodes.map((item) => node(item, order++))

  for (const edge of diagram.edges ?? []) {
    const from = byId.get(edge.from)
    const to = byId.get(edge.to)
    if (!from || !to)
      throw new Error(
        `Diagram "${diagram.title}" has a wire to a missing node: ${edge.from} → ${edge.to}`,
      )
    const fx = from.x + from.w / 2
    const fy = from.y + from.h / 2
    const tx = to.x + to.w / 2
    const ty = to.y + to.h / 2
    const length = Math.hypot(tx - fx, ty - fy) || 1
    const bend = edge.bend ?? 0
    const mx = (fx + tx) / 2 + (-(ty - fy) / length) * bend
    const my = (fy + ty) / 2 + ((tx - fx) / length) * bend
    const [sx, sy] = exit(from, mx, my)
    const [ex, ey] = exit(to, mx, my)
    const d = `M${point(sx, sy)} Q${point(mx, my)} ${point(ex, ey)}`
    const parts = [
      `<g class="dg-edge" data-edge="" data-from="${edge.from}" data-to="${edge.to}" style="--i:${order++};--depth:${depth.get(edge.from) ?? 0}">`,
      `<path class="dg-wire${edge.dashed ? ' is-dashed' : ''}" d="${d}" pathLength="1"/>`,
      `<path class="dg-pulse dg-pulse-${edge.carries ?? 'frame'}" d="${d}" pathLength="1" aria-hidden="true"/>`,
      arrowhead(ex, ey, Math.atan2(ey - my, ex - mx)),
    ]
    if (edge.both) parts.push(arrowhead(sx, sy, Math.atan2(sy - my, sx - mx)))
    if (edge.label) {
      const lx = 0.25 * sx + 0.5 * mx + 0.25 * ex
      const ly = 0.25 * sy + 0.5 * my + 0.25 * ey
      const lines = edge.label.split('\n')
      const width = Math.max(...lines.map((text) => text.length)) * 8.6 + 22
      const height = lines.length * 20 + 12
      parts.push(
        `<rect class="dg-chip" x="${round(lx - width / 2)}" y="${round(ly - height / 2)}" width="${round(width)}" height="${round(height)}" rx="${round(height / 2)}"/>`,
        textBlock(lx, ly, lines, 15, 'dg-chip-text'),
      )
    }
    parts.push('</g>')
    wires.push(parts.join(''))
  }

  const texts = (diagram.texts ?? []).map(
    (text) =>
      `<g class="dg-node dg-note" style="--i:${order}">${textBlock(text.x, text.y, text.text.split('\n'), text.size ?? 16, 'dg-detail', text.anchor ?? 'middle')}</g>`,
  )

  // Wires go under the boxes, so a pulse slides in and out of them.
  return `<svg class="dg" viewBox="0 0 ${diagram.width} ${diagram.height}" role="img" aria-label="${escape(diagram.title)}">${wires.join('')}${nodes.join('')}${texts.join('')}</svg>`
}
