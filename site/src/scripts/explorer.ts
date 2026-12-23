// The codebase explorer's behaviour. Areas start as closed black boxes; a
// click opens one and shows its parts. A part opens its code and its files,
// and any file in the repository opens highlighted, fetched from GitHub. The
// ways to use Suitecut light their path through the map. A camera moves over
// it all (drag, wheel, pinch, keys) and the address bar keeps the view.
import { type HighlighterCore, type LanguageInput } from 'shiki/core'

interface PartData {
  id: string
  region: string
  group: string
  name: string
  kind: string
  plain: string
  paths: { path: string; folder: boolean }[]
  files: string[]
  doc?: { label: string; href: string }
  code: boolean
  x: number
  y: number
  w: number
  h: number
}

interface RegionData {
  id: string
  name: string
  box?: { line: string }
  parts: string[]
  x: number
  y: number
  w: number
  h: number
}

interface LinkData {
  from: string
  to: string
  label?: string
  both?: boolean
  dashed?: boolean
  route?: 'h' | { lane: number } | { side: number }
  view?: string
}

interface ViewData {
  id: string
  name: string
  line: string
  parts: string[]
  tabs: string[]
}

interface ExplorerData {
  repo: string
  groups: Record<string, string>
  parts: PartData[]
  regions: RegionData[]
  links: LinkData[]
  views: ViewData[]
  files: string[]
  /** As sent: each file as its folder's number in `folders` and its name. */
  folders?: string[]
  icons: { names: string[]; files: number[]; folders: Record<string, [number, number]> }
  world: { width: number; height: number }
}

interface Bounds {
  x: number
  y: number
  w: number
  h: number
}

const escape = (text: string) =>
  text
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')

const clamp = (value: number, min: number, max: number) => Math.min(max, Math.max(min, value))
const round = (value: number) => Math.round(value * 10) / 10
const basename = (path: string) => path.slice(path.lastIndexOf('/') + 1)

/** A Material icon from the page's sprite. */
const iconUse = (name: string) =>
  `<svg class="ex-ficon" aria-hidden="true"><use href="#mi-${name}"/></svg>`

const icons = {
  close: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M4 4l8 8M12 4l-8 8"/></svg>',
  chevron: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M6 3.5 10.5 8 6 12.5"/></svg>',
  back: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M10 3.5 5.5 8l4.5 4.5"/></svg>',
  wrap: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M2.5 4h11M2.5 8h9a2.25 2.25 0 0 1 0 4.5H8.5M10 11 8.5 12.5 10 14M2.5 12.5h3"/></svg>',
  copy: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M5.5 5.5h8v8h-8zM10.5 5.5v-3h-8v8h3"/></svg>',
  check: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="m3 8.5 3 3 7-7"/></svg>',
  // GitHub's mark (Octicons, MIT).
  github:
    '<svg class="ex-gh-mark" viewBox="0 0 16 16" aria-hidden="true"><path d="M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27.68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.01 8.01 0 0 0 16 8c0-4.42-3.58-8-8-8Z"/></svg>',
}

// ---- Highlighting files, loaded only when a file is opened ----
const grammars: Record<string, LanguageInput> = {
  c: () => import('shiki/langs/c.mjs'),
  cpp: () => import('shiki/langs/cpp.mjs'),
  'objective-cpp': () => import('shiki/langs/objective-cpp.mjs'),
  python: () => import('shiki/langs/python.mjs'),
  markdown: () => import('shiki/langs/markdown.mjs'),
  json: () => import('shiki/langs/json.mjs'),
  cmake: () => import('shiki/langs/cmake.mjs'),
  shellscript: () => import('shiki/langs/shellscript.mjs'),
  typescript: () => import('shiki/langs/typescript.mjs'),
  javascript: () => import('shiki/langs/javascript.mjs'),
  astro: () => import('shiki/langs/astro.mjs'),
  yaml: () => import('shiki/langs/yaml.mjs'),
  css: () => import('shiki/langs/css.mjs'),
  html: () => import('shiki/langs/html.mjs'),
  diff: () => import('shiki/langs/diff.mjs'),
  xml: () => import('shiki/langs/xml.mjs'),
  toml: () => import('shiki/langs/toml.mjs'),
}

const byExtension: Record<string, string> = {
  c: 'c',
  cc: 'cpp',
  cpp: 'cpp',
  cxx: 'cpp',
  h: 'cpp',
  hh: 'cpp',
  hpp: 'cpp',
  inc: 'cpp',
  mm: 'objective-cpp',
  m: 'objective-cpp',
  py: 'python',
  md: 'markdown',
  json: 'json',
  cmake: 'cmake',
  sh: 'shellscript',
  bash: 'shellscript',
  ts: 'typescript',
  mts: 'typescript',
  js: 'javascript',
  mjs: 'javascript',
  cjs: 'javascript',
  astro: 'astro',
  yml: 'yaml',
  yaml: 'yaml',
  css: 'css',
  html: 'html',
  patch: 'diff',
  diff: 'diff',
  xml: 'xml',
  plist: 'xml',
  svg: 'xml',
  entitlements: 'xml',
  toml: 'toml',
}

const binary = new Set(
  'png jpg jpeg gif webp ico icns woff woff2 ttf otf pdf zip gz mp4 webm wasm'.split(' '),
)

const extension = (path: string) => {
  const name = basename(path)
  const dot = name.lastIndexOf('.')
  return dot > 0 ? name.slice(dot + 1).toLowerCase() : ''
}

const languageOf = (path: string) => {
  const name = basename(path)
  if (name === 'CMakeLists.txt') return 'cmake'
  return byExtension[extension(path)] ?? 'text'
}

let highlighter: Promise<HighlighterCore> | undefined

async function highlight(code: string, lang: string): Promise<string> {
  highlighter ??= (async () => {
    const [{ createHighlighterCore }, { createJavaScriptRegexEngine }] = await Promise.all([
      import('shiki/core'),
      import('shiki/engine/javascript'),
    ])
    return createHighlighterCore({
      themes: [import('shiki/themes/one-light.mjs')],
      langs: [],
      engine: createJavaScriptRegexEngine({ forgiving: true }),
    })
  })()
  let shiki: HighlighterCore
  try {
    shiki = await highlighter
  } catch (error) {
    // Let the next file try again.
    highlighter = undefined
    throw error
  }
  const grammar = grammars[lang]
  if (!grammar) return shiki.codeToHtml(code, { lang: 'text', theme: 'one-light' })
  if (!shiki.getLoadedLanguages().includes(lang)) await shiki.loadLanguage(grammar)
  return shiki.codeToHtml(code, { lang, theme: 'one-light' })
}

const fetched = new Map<string, Promise<string>>()

/** Starts loading the highlighter and a language's grammar, so a file opens without waiting. */
function warm(lang: string): void {
  void highlight('', lang).catch(() => undefined)
}

// ---- The tree of every file ----
interface Folder {
  path: string
  folders: Map<string, Folder>
  files: string[]
  count: number
}

function buildTree(files: readonly string[]): Folder {
  const top: Folder = { path: '', folders: new Map(), files: [], count: 0 }
  for (const file of files) {
    const names = file.split('/')
    let folder = top
    folder.count += 1
    for (const name of names.slice(0, -1)) {
      let next = folder.folders.get(name)
      if (!next) {
        next = {
          path: folder.path ? `${folder.path}/${name}` : name,
          folders: new Map(),
          files: [],
          count: 0,
        }
        folder.folders.set(name, next)
      }
      next.count += 1
      folder = next
    }
    folder.files.push(file)
  }
  return top
}

export function mountExplorer(): (() => void) | undefined {
  const root = document.querySelector<HTMLElement>('[data-explorer]')
  const source = document.getElementById('explorer-data')
  if (!root || !source?.textContent) return undefined
  const sent = JSON.parse(source.textContent) as Omit<ExplorerData, 'files' | 'parts'> & {
    folders: string[]
    files: [number, string][]
    parts: (Omit<PartData, 'files'> & { files: number[] })[]
  }
  const files = sent.files.map(([folder, name]) =>
    sent.folders[folder] ? `${sent.folders[folder]}/${name}` : name,
  )
  const data: ExplorerData = {
    ...sent,
    files,
    parts: sent.parts.map((part) => ({
      ...part,
      files: part.files.map((index) => files[index] ?? '').filter(Boolean),
    })),
  }
  const shell: HTMLElement = root
  const iconByFile = new Map(
    data.files.map((path, i) => [path, data.icons.names[data.icons.files[i] ?? -1] ?? 'file']),
  )
  const fileIcon = (path: string) => iconUse(iconByFile.get(path) ?? 'file')
  const folderIconName = (path: string, expanded: boolean) =>
    data.icons.names[data.icons.folders[path]?.[expanded ? 1 : 0] ?? -1] ??
    (expanded ? 'folder-open' : 'folder')

  const pick = <T extends Element>(selector: string): T => {
    const found = root.querySelector<T>(selector)
    if (!found) throw new Error(`The explorer is missing ${selector}`)
    return found
  }
  const stage = pick<HTMLElement>('[data-stage]')
  const worldEl = pick<HTMLElement>('[data-world]')
  const wireLayer = pick<SVGGElement>('[data-wire-layer]')
  const panel = pick<HTMLElement>('[data-panel]')
  const handle = pick<HTMLElement>('[data-resize]')

  // The panel's width, set by dragging its left edge, kept apart for parts and
  // files and remembered between visits.
  const widthKey = 'suitecut-explorer-panel'
  const widths: { part?: string; file?: string } = (() => {
    try {
      return JSON.parse(localStorage.getItem(widthKey) ?? '{}') as { part?: string; file?: string }
    } catch {
      return {}
    }
  })()
  /** Puts the drag handle on the panel's left edge; only beside a wide map. */
  const kind = () => (panel.classList.contains('is-wide') ? 'file' : 'part')
  const placeHandle = () => {
    const side = stage.clientWidth > 900
    // A saved width applies beside the map, never to the sheet a narrow map uses.
    if (!handle.classList.contains('is-dragging'))
      panel.style.width = side ? (widths[kind()] ?? '') : ''
    handle.hidden = panel.hidden || !side
    if (!handle.hidden) handle.style.right = `${stage.clientWidth - panel.offsetLeft - 5}px`
  }
  const search = pick<HTMLInputElement>('[data-search]')
  const results = pick<HTMLElement>('[data-results]')
  const treeEl = pick<HTMLElement>('[data-tree]')
  const zoomLevel = pick<HTMLOutputElement>('[data-zoom-level]')
  const still = matchMedia('(prefers-reduced-motion: reduce)').matches

  const partById = new Map(data.parts.map((part) => [part.id, part]))
  const regionById = new Map(data.regions.map((region) => [region.id, region]))
  const viewById = new Map(data.views.map((view) => [view.id, view]))
  const partEls = new Map(
    [...root.querySelectorAll<HTMLElement>('[data-part]')].map((el) => [el.dataset.part ?? '', el]),
  )
  const boxEls = new Map(
    [...root.querySelectorAll<HTMLElement>('[data-box]')].map((el) => [el.dataset.box ?? '', el]),
  )
  const regionEls = new Map(
    [...root.querySelectorAll<HTMLElement>('[data-region]')].map((el) => [
      el.dataset.region ?? '',
      el,
    ]),
  )
  const viewButtons = [...root.querySelectorAll<HTMLElement>('[data-view]')]

  const controller = new AbortController()
  const on = (
    target: EventTarget,
    type: string,
    handler: (event: never) => void,
    options: AddEventListenerOptions = {},
  ) =>
    target.addEventListener(type, handler as EventListener, {
      ...options,
      signal: controller.signal,
    })

  // ---- State ----
  const open = new Set<string>()
  let view = ''
  let selected: string | undefined
  let file: string | undefined
  let found: string[] = []

  const isOpen = (regionId: string) => !regionById.get(regionId)?.box || open.has(regionId)
  const visibleLinks = () => data.links.filter((link) => !link.view || link.view === view)

  // ---- Camera ----
  const camera = { x: 0, y: 0, k: 1 }
  const minZoom = 0.1
  const maxZoom = 2.2

  const apply = () => {
    worldEl.style.transform = `translate(${camera.x}px, ${camera.y}px) scale(${camera.k})`
    worldEl.style.setProperty('--zoom', String(camera.k))
    root.classList.toggle('is-mid', camera.k < 0.62)
    root.classList.toggle('is-far', camera.k < 0.36)
    zoomLevel.value = `${Math.round(camera.k * 100)}%`
  }

  let flyTimer = 0
  const fly = (animate: boolean) => {
    window.clearTimeout(flyTimer)
    if (!animate || still) {
      worldEl.classList.remove('is-flying')
      return
    }
    worldEl.classList.add('is-flying')
    flyTimer = window.setTimeout(() => worldEl.classList.remove('is-flying'), 700)
  }

  // Leaves room for the panel when it is open, so what it describes stays in view.
  const frame = (bounds: Bounds, animate = true, padding = 48, cap = 1.1) => {
    const rect = stage.getBoundingClientRect()
    if (!rect.width || !rect.height) return
    // On a wide map the panel covers the right; on a narrow one, the bottom.
    const showing = !panel.hidden
    const wide = rect.width > 900
    const width = rect.width - (showing && wide ? panel.offsetWidth + 12 : 0)
    const top = 52
    const height = rect.height - (showing && !wide ? panel.offsetHeight + 12 : 0)
    const k = clamp(
      Math.min((width - padding * 2) / bounds.w, (height - top - padding * 2) / bounds.h, cap),
      minZoom,
      maxZoom,
    )
    camera.k = k
    camera.x = width / 2 - (bounds.x + bounds.w / 2) * k
    camera.y = top + (height - top) / 2 - (bounds.y + bounds.h / 2) * k
    fly(animate)
    apply()
  }

  const union = (items: Bounds[]): Bounds | undefined => {
    if (!items.length) return undefined
    const x = Math.min(...items.map((b) => b.x))
    const y = Math.min(...items.map((b) => b.y))
    const right = Math.max(...items.map((b) => b.x + b.w))
    const bottom = Math.max(...items.map((b) => b.y + b.h))
    return { x, y, w: right - x, h: bottom - y }
  }

  const fitAll = (animate = true) =>
    frame({ x: 0, y: 0, w: data.world.width, h: data.world.height }, animate, 24)

  const zoomAt = (factor: number, px: number, py: number, animate = false) => {
    const k = clamp(camera.k * factor, minZoom, maxZoom)
    camera.x = px - ((px - camera.x) * k) / camera.k
    camera.y = py - ((py - camera.y) * k) / camera.k
    camera.k = k
    fly(animate)
    apply()
  }

  const zoomCentre = (factor: number) => {
    const rect = stage.getBoundingClientRect()
    zoomAt(factor, rect.width / 2, rect.height / 2, true)
  }

  // ---- Wires: between parts, or the closed boxes that hold them ----
  /** Where a link ends: the part, or its area's box while that is closed. */
  const end = (partId: string) => {
    const part = partById.get(partId)
    if (!part) return undefined
    if (isOpen(part.region)) return { key: part.id, bounds: part as Bounds, part: true }
    const region = regionById.get(part.region)
    return region ? { key: `box:${region.id}`, bounds: region as Bounds, part: false } : undefined
  }

  const route = (a: Bounds, b: Bounds, how?: LinkData['route']) => {
    const acx = a.x + a.w / 2
    const acy = a.y + a.h / 2
    const bcx = b.x + b.w / 2
    const bcy = b.y + b.h / 2
    if (how && typeof how === 'object' && 'lane' in how) {
      const [sx, sy, ex, ey, y] = [a.x + a.w, acy, b.x, bcy, how.lane]
      return {
        d: `M${sx} ${sy} C${sx + 30} ${sy} ${sx + 30} ${y} ${sx + 60} ${y} L${ex - 60} ${y} C${ex - 30} ${y} ${ex - 30} ${ey} ${ex} ${ey}`,
        lx: (sx + ex) / 2,
        ly: y,
      }
    }
    if (how && typeof how === 'object' && 'side' in how) {
      const [sx, sy, ex, ey, x] = [a.x + a.w, acy, b.x + b.w, bcy, how.side]
      const c = x + (x - Math.max(sx, ex)) * 0.4
      return { d: `M${sx} ${sy} C${c} ${sy} ${c} ${ey} ${ex} ${ey}`, lx: x, ly: (sy + ey) / 2 }
    }
    const dx = bcx - acx
    const dy = bcy - acy
    const sideways = how === 'h' || Math.abs(dx) - (a.w + b.w) / 2 > Math.abs(dy) - (a.h + b.h) / 2
    let s: [number, number]
    let e: [number, number]
    let c1: [number, number]
    let c2: [number, number]
    // Where the boxes face each other the wire runs level: it lands opposite its
    // source, so wires into one big box arrive apart instead of on one point.
    const level = (value: number, from: number, size: number) => {
      const inset = Math.min(16, size / 2)
      return clamp(value, from + inset, from + size - inset)
    }
    if (sideways) {
      const sign = dx >= 0 ? 1 : -1
      const ey = level(acy, b.y, b.h)
      s = [sign > 0 ? a.x + a.w : a.x, level(ey, a.y, a.h)]
      e = [sign > 0 ? b.x : b.x + b.w, ey]
      const bend = Math.max(24, Math.abs(e[0] - s[0]) / 2)
      c1 = [s[0] + sign * bend, s[1]]
      c2 = [e[0] - sign * bend, e[1]]
    } else {
      const sign = dy >= 0 ? 1 : -1
      const ex = level(acx, b.x, b.w)
      s = [level(ex, a.x, a.w), sign > 0 ? a.y + a.h : a.y]
      e = [ex, sign > 0 ? b.y : b.y + b.h]
      const bend = Math.max(24, Math.abs(e[1] - s[1]) / 2)
      c1 = [s[0], s[1] + sign * bend]
      c2 = [e[0], e[1] - sign * bend]
    }
    return {
      d: `M${round(s[0])} ${round(s[1])} C${round(c1[0])} ${round(c1[1])} ${round(c2[0])} ${round(c2[1])} ${round(e[0])} ${round(e[1])}`,
      lx: (s[0] + 3 * c1[0] + 3 * c2[0] + e[0]) / 8,
      ly: (s[1] + 3 * c1[1] + 3 * c2[1] + e[1]) / 8,
    }
  }

  let wires: { el: SVGGElement; links: LinkData[] }[] = []

  const drawWires = () => {
    const merged = new Map<string, { a: Bounds; b: Bounds; links: LinkData[]; exact: boolean }>()
    for (const link of visibleLinks()) {
      const a = end(link.from)
      const b = end(link.to)
      if (!a || !b || a.key === b.key) continue
      const key = `${a.key}>${b.key}`
      const entry = merged.get(key)
      if (entry) entry.links.push(link)
      else merged.set(key, { a: a.bounds, b: b.bounds, links: [link], exact: a.part && b.part })
    }
    wireLayer.innerHTML = [...merged.values()]
      .map(({ a, b, links, exact }, index) => {
        const first = links[0]
        if (!first) return ''
        const path = route(a, b, exact ? first.route : undefined)
        const label = links.length === 1 ? (first.label ?? '') : ''
        const classes = ['ex-wire-line', first.dashed && 'is-dashed', first.both && 'is-both']
        return `<g class="ex-wire" data-wire="${index}">
          <path class="${classes.filter(Boolean).join(' ')}" d="${path.d}"/>
          <path class="ex-wire-flow" d="${path.d}"/>
          ${
            label
              ? `<g class="ex-wire-label" transform="translate(${round(path.lx)} ${round(path.ly)})"><rect x="${-(label.length * 3.6 + 10)}" y="-11" width="${label.length * 7.2 + 20}" height="22"/><text text-anchor="middle" dominant-baseline="central">${escape(label)}</text></g>`
              : ''
          }
        </g>`
      })
      .join('')
    const groups = [...merged.values()]
    wires = [...wireLayer.querySelectorAll<SVGGElement>('[data-wire]')].map((el) => ({
      el,
      links: groups[Number(el.dataset.wire)]?.links ?? [],
    }))
  }

  // ---- Boxes ----
  const syncBoxes = () => {
    for (const region of data.regions) {
      if (!region.box) continue
      const shown = open.has(region.id)
      boxEls.get(region.id)?.classList.toggle('is-open', shown)
      regionEls.get(region.id)?.classList.toggle('is-closed', !shown)
      for (const id of region.parts) {
        const el = partEls.get(id)
        el?.classList.toggle('is-boxed', !shown)
        el?.toggleAttribute('inert', !shown)
      }
    }
    drawWires()
    light()
  }

  const openRegions = (ids: Iterable<string>) => {
    for (const id of ids) if (regionById.get(id)?.box) open.add(id)
    syncBoxes()
  }

  const openRegion = (id: string) => {
    const region = regionById.get(id)
    if (!region) return
    openRegions([id])
    const only = region.parts.length === 1 ? region.parts[0] : undefined
    if (only) selectPart(only)
    else frame(region, true, 36, 1)
  }

  const closeRegion = (id: string) => {
    open.delete(id)
    if (selected && partById.get(selected)?.region === id) closePanel()
    syncBoxes()
  }

  // ---- Lighting ----
  const neighbours = (id: string) => {
    const near = new Set<string>()
    for (const link of visibleLinks()) {
      if (link.from === id) near.add(link.to)
      if (link.to === id) near.add(link.from)
    }
    return near
  }

  function light() {
    let lit = new Set<string>()
    if (selected) lit = new Set([selected, ...neighbours(selected)])
    else if (view) lit = new Set(viewById.get(view)?.parts ?? [])
    else if (found.length) lit = new Set(found)
    shell.classList.toggle('is-focused', lit.size > 0)
    for (const [id, el] of partEls) {
      el.classList.toggle('is-lit', lit.has(id))
      el.classList.toggle('is-selected', id === selected)
    }
    for (const region of data.regions) {
      boxEls.get(region.id)?.classList.toggle(
        'is-lit',
        region.parts.some((id) => lit.has(id)),
      )
    }
    for (const wire of wires) {
      const on = wire.links.some((link) =>
        selected
          ? link.from === selected || link.to === selected
          : lit.has(link.from) && lit.has(link.to),
      )
      wire.el.classList.toggle('is-lit', on)
    }
    for (const button of viewButtons) {
      button.setAttribute('aria-pressed', String((button.dataset.view ?? '') === view))
    }
  }

  // ---- The address bar ----
  const remember = () => {
    const url = new URL(window.location.href)
    url.search = ''
    if (file) url.searchParams.set('file', file)
    else if (selected) url.searchParams.set('part', selected)
    else if (view) url.searchParams.set('view', view)
    if (search.value.trim()) url.searchParams.set('q', search.value.trim())
    history.replaceState(history.state, '', url)
  }

  // ---- The panel ----
  const github = (path: string, folder = false) =>
    `${data.repo}/${folder ? 'tree' : 'blob'}/main/${path.split('/').map(encodeURIComponent).join('/')}`

  const githubLink = (href: string) =>
    `<a class="ex-gh" href="${href}" target="_blank" rel="noopener noreferrer" aria-label="Open on GitHub" title="Open on GitHub">${icons.github}</a>`

  // Word wrap for code, remembered between visits.
  const wrapKey = 'suitecut-explorer-wrap'
  let wrapped = localStorage.getItem(wrapKey) === '1'
  const wrapButton = () =>
    `<button type="button" class="ex-icon-button" data-wrap aria-pressed="${wrapped}" aria-label="Wrap long lines" title="Wrap long lines">${icons.wrap}</button>`
  const copyButton = () =>
    `<button type="button" class="ex-icon-button" data-copy aria-label="Copy" title="Copy">${icons.copy}</button>`
  const setWrap = (value: boolean) => {
    wrapped = value
    localStorage.setItem(wrapKey, value ? '1' : '0')
    panel.classList.toggle('is-wrapped', value)
    panel
      .querySelectorAll('[data-wrap]')
      .forEach((el) => el.setAttribute('aria-pressed', String(value)))
  }

  const codeFrom = (key: string) => {
    const template = root.parentElement?.querySelector<HTMLTemplateElement>(
      `template[data-code="${key}"]`,
    )
    return template?.content.cloneNode(true)
  }

  const codeBlock = (tabs: string[] = []) =>
    `<div class="ex-code"><div class="ex-code-bar">${tabs
      .map(
        (tab, index) =>
          `<button type="button" data-code-tab="${index}" aria-pressed="${index === 0}">${escape(tab)}</button>`,
      )
      .join(
        '',
      )}<span class="ex-code-tools">${wrapButton()}${copyButton()}</span></div><div data-code-slot></div></div>`

  const fillCode = (key: string) => {
    const slot = panel.querySelector('[data-code-slot]')
    const code = codeFrom(key)
    if (slot && code) slot.replaceChildren(code)
  }

  const head = (crumb: string, back?: { id: string; name: string }, tools = '') =>
    `<div class="ex-head"><div class="ex-crumb">${
      back
        ? `<button type="button" class="ex-back" data-goto="${back.id}" title="Back to ${escape(back.name)}">${icons.back}<span>${escape(back.name)}</span></button>`
        : crumb
    }</div><div class="ex-head-tools">${tools}<button type="button" class="ex-x" data-close aria-label="Close" title="Close">${icons.close}</button></div></div>`

  const showPanel = (html: string, wide = false) => {
    panel.innerHTML = html
    panel.classList.toggle('is-wide', wide)
    panel.classList.toggle('is-wrapped', wrapped)
    panel.hidden = false
    panel.scrollTop = 0
    placeHandle()
  }

  const closePanel = () => {
    panel.hidden = true
    handle.hidden = true
    panel.innerHTML = ''
    selected = undefined
    file = undefined
    view = ''
    markFile()
    light()
    remember()
  }

  /** How a file is shown under its part: from the part's folder down. */
  const shortName = (part: PartData, path: string) => {
    const owner = part.paths.find((item) => item.folder && path.startsWith(`${item.path}/`))
    return owner ? `${basename(owner.path)}/${path.slice(owner.path.length + 1)}` : basename(path)
  }

  function selectPart(id: string, move = true) {
    const part = partById.get(id)
    if (!part) return
    openRegions([part.region])
    selected = id
    file = undefined
    view = ''
    const near = [...neighbours(id)]
    const region = regionById.get(part.region)
    const folder = part.paths.length === 1 ? part.paths[0] : undefined
    showPanel(`
      ${head(escape(region?.box ? region.name : (data.groups[part.group] ?? '')))}
      <h2>${escape(part.name)}</h2>
      <p class="ex-plain">${escape(part.plain)}</p>
      ${part.code ? codeBlock() : ''}
      ${
        part.files.length
          ? `<h3>${part.files.length} ${part.files.length === 1 ? 'file' : 'files'}${
              folder ? githubLink(github(folder.path, folder.folder)) : ''
            }</h3><ul class="ex-files">${part.files
              .map(
                (path) =>
                  `<li><button type="button" class="ex-row is-file" data-file="${escape(path)}" title="${escape(path)}">${fileIcon(path)}<span>${escape(shortName(part, path))}</span></button></li>`,
              )
              .join('')}</ul>`
          : ''
      }
      ${
        near.length
          ? `<h3>Connected</h3><div class="ex-chips">${near
              .map((other) => {
                const item = partById.get(other)
                return item
                  ? `<button type="button" data-goto="${item.id}">${escape(item.name)}</button>`
                  : ''
              })
              .join('')}</div>`
          : ''
      }
      ${part.doc ? `<a class="ex-doc" href="${part.doc.href}">${escape(part.doc.label)}</a>` : ''}
    `)
    if (part.code) fillCode(`part:${id}`)
    markFile()
    light()
    if (move) {
      const ends = [id, ...near].map((other) => end(other)?.bounds).filter((b): b is Bounds => !!b)
      const bounds = union(ends)
      if (bounds) frame(bounds, true, 56, 1)
    }
    remember()
  }

  const showView = (id: string) => {
    const chosen = viewById.get(id)
    if (!chosen) {
      reset()
      return
    }
    view = id
    selected = undefined
    file = undefined
    open.clear()
    openRegions(chosen.parts.map((part) => partById.get(part)?.region ?? ''))
    showPanel(`
      ${head('How you use it')}
      <h2>${escape(chosen.name)}</h2>
      <p class="ex-plain">${escape(chosen.line)}</p>
      ${codeBlock(chosen.tabs)}
      <h3>Goes through</h3>
      <div class="ex-chips">${chosen.parts
        .map((part) => {
          const item = partById.get(part)
          return item
            ? `<button type="button" data-goto="${item.id}">${escape(item.name)}</button>`
            : ''
        })
        .join('')}</div>
    `)
    fillCode(`view:${id}:0`)
    markFile()
    light()
    const bounds = union(
      chosen.parts.map((part) => end(part)?.bounds).filter((b): b is Bounds => !!b),
    )
    if (bounds) frame(bounds, true, 48, 1)
    remember()
  }

  const ownerOf = (path: string) => {
    let best: { part: PartData; length: number } | undefined
    for (const part of data.parts) {
      for (const item of part.paths) {
        const match = path === item.path || path.startsWith(`${item.path}/`)
        if (match && item.path.length > (best?.length ?? -1))
          best = { part, length: item.path.length }
      }
    }
    return best?.part
  }

  /** A file's text from GitHub, fetched once. */
  const load = (path: string): Promise<string> => {
    let request = fetched.get(path)
    if (!request) {
      const raw = `https://raw.githubusercontent.com/${data.repo.replace('https://github.com/', '')}/main/${path
        .split('/')
        .map(encodeURIComponent)
        .join('/')}`
      request = fetch(raw).then((response) => {
        if (!response.ok) throw new Error(String(response.status))
        return response.text()
      })
      request.catch(() => fetched.delete(path))
      fetched.set(path, request)
    }
    return request
  }

  // A file row under the pointer starts its download and its grammar: by the click, both are
  // usually there.
  const prefetch = (event: Event) => {
    const row = (event.target as Element | null)?.closest<HTMLElement>('[data-file]')
    const path = row?.dataset.file
    if (!path || binary.has(extension(path))) return
    void load(path).catch(() => undefined)
    warm(languageOf(path))
  }
  root.addEventListener('pointerover', prefetch, { passive: true, signal: controller.signal })
  root.addEventListener('focusin', prefetch, { signal: controller.signal })
  // The highlighter itself is the same for every file: load it once the page has settled.
  window.setTimeout(() => warm('text'), 1200)

  const openFile = async (path: string) => {
    if (!data.files.includes(path)) return
    const owner = ownerOf(path)
    file = path
    view = ''
    selected = undefined
    if (owner) {
      openRegions([owner.region])
      selected = owner.id
    }
    const folders = path.split('/').slice(0, -1)
    showPanel(
      `
      ${head(
        '',
        owner ? { id: owner.id, name: owner.name } : undefined,
        wrapButton() + copyButton() + githubLink(github(path)),
      )}
      <article class="ex-file">
        <h2 class="ex-file-name">${fileIcon(path)}<span>${escape(basename(path))}</span></h2>
        <nav class="ex-path" aria-label="Folders">${folders
          .map(
            (name, i) =>
              `<button type="button" data-folder="${escape(folders.slice(0, i + 1).join('/'))}">${escape(name)}</button>`,
          )
          .join('<span aria-hidden="true">/</span>')}</nav>
        <div data-file-body><p class="ex-file-state">Loading…</p></div>
      </article>`,
      true,
    )
    markFile()
    revealFile(path)
    light()
    if (owner) {
      const bounds = end(owner.id)?.bounds
      if (bounds) frame(bounds, true, 80, 1)
    }
    remember()

    const body = panel.querySelector<HTMLElement>('[data-file-body]')
    if (!body) return
    if (binary.has(extension(path))) {
      body.innerHTML = `<p class="ex-file-state">Not a text file. Open it on GitHub.</p>`
      return
    }
    let text: string
    try {
      text = await load(path)
    } catch {
      if (file === path)
        body.innerHTML = `<p class="ex-file-state">Couldn’t load it here. Open it on GitHub.</p>`
      return
    }
    if (file !== path) return
    if (text.includes('\u0000')) {
      body.innerHTML = `<p class="ex-file-state">Not a text file. Open it on GitHub.</p>`
      return
    }
    const lines = text.split('\n').length
    body.innerHTML = '<div class="ex-code"><div data-code-slot></div></div>'
    const slot = body.querySelector<HTMLElement>('[data-code-slot]')
    if (!slot) return
    // The line numbers' column fits the longest number.
    slot.style.setProperty('--digits', String(String(lines).length))
    slot.innerHTML = `<pre class="shiki"><code>${escape(text)}</code></pre>`
    try {
      const html = await highlight(text.replace(/\n$/, ''), languageOf(path))
      if (file === path) slot.innerHTML = html
    } catch {
      // Plain text is already showing.
    }
  }

  function reset() {
    closePanel()
    open.clear()
    syncBoxes()
    fitAll()
  }

  // ---- The file tree ----
  const tree = buildTree(data.files)
  const folderByPath = new Map<string, Folder>()
  const index = (folder: Folder) => {
    folderByPath.set(folder.path, folder)
    folder.folders.forEach(index)
  }
  index(tree)

  const renderFolder = (folder: Folder) => {
    const list = document.createElement('ul')
    list.setAttribute('role', 'group')
    const folders = [...folder.folders.values()].sort((a, b) => a.path.localeCompare(b.path))
    list.innerHTML = [
      ...folders.map(
        (child) =>
          `<li role="treeitem" aria-expanded="false"><button type="button" class="ex-row is-folder" data-dir="${escape(child.path)}" aria-expanded="false">${icons.chevron}${iconUse(folderIconName(child.path, false))}<span>${escape(basename(child.path))}</span><small>${child.count}</small></button></li>`,
      ),
      ...folder.files.map(
        (path) =>
          `<li role="treeitem"><button type="button" class="ex-row is-file" data-file="${escape(path)}" title="${escape(path)}">${fileIcon(path)}<span>${escape(basename(path))}</span></button></li>`,
      ),
    ].join('')
    return list
  }

  const toggleFolder = (button: HTMLElement, force?: boolean) => {
    const item = button.parentElement
    const folder = folderByPath.get(button.dataset.dir ?? '')
    if (!item || !folder) return
    const expanded = button.getAttribute('aria-expanded') === 'true'
    const next = force ?? !expanded
    if (next === expanded) return
    button.setAttribute('aria-expanded', String(next))
    button
      .querySelector('.ex-ficon use')
      ?.setAttribute('href', `#mi-${folderIconName(folder.path, next)}`)
    item.setAttribute('aria-expanded', String(next))
    if (next) item.append(renderFolder(folder))
    else item.querySelector(':scope > ul')?.remove()
  }

  const markFile = () => {
    treeEl.querySelectorAll('.ex-row.is-current').forEach((el) => el.classList.remove('is-current'))
    if (!file) return
    treeEl.querySelector(`[data-file="${CSS.escape(file)}"]`)?.classList.add('is-current')
  }

  /** Opens a folder in the tree and brings it into view. */
  function revealFolder(dir: string) {
    const names = dir.split('/')
    let row: HTMLElement | null = null
    for (let i = 1; i <= names.length; i += 1) {
      row = treeEl.querySelector<HTMLElement>(
        `[data-dir="${CSS.escape(names.slice(0, i).join('/'))}"]`,
      )
      if (row) toggleFolder(row, true)
    }
    if (!row || !results.hidden) return
    row.scrollIntoView({ block: 'nearest' })
    row.focus({ preventScroll: true })
  }

  function revealFile(path: string) {
    const names = path.split('/').slice(0, -1)
    for (let i = 1; i <= names.length; i += 1) {
      const dir = names.slice(0, i).join('/')
      const button = treeEl.querySelector<HTMLElement>(`[data-dir="${CSS.escape(dir)}"]`)
      if (button) toggleFolder(button, true)
    }
    markFile()
    const row = treeEl.querySelector<HTMLElement>(`[data-file="${CSS.escape(path)}"]`)
    if (row && results.hidden) row.scrollIntoView({ block: 'nearest' })
  }

  treeEl.replaceChildren(renderFolder(tree))

  // ---- Search: parts and files ----
  const runSearch = () => {
    const query = search.value.trim().toLowerCase()
    if (!query) {
      found = []
      results.hidden = true
      treeEl.hidden = false
      light()
      return
    }
    const parts = data.parts.filter((part) =>
      [part.name, part.kind, part.plain, ...part.paths.map((p) => p.path)]
        .join(' ')
        .toLowerCase()
        .includes(query),
    )
    // Files whose own name matches come first.
    const rank = (path: string) => (basename(path).toLowerCase().includes(query) ? 0 : 1)
    const files = data.files
      .filter((path) => path.toLowerCase().includes(query))
      .sort((a, b) => rank(a) - rank(b) || a.localeCompare(b))
    found = parts.map((part) => part.id)
    const shown = files.slice(0, 200)
    results.innerHTML = `
      ${
        parts.length
          ? `<h2>Parts</h2><ul>${parts
              .map(
                (part) =>
                  `<li><button type="button" class="ex-row" data-goto="${part.id}"><span>${escape(part.name)}</span><small>${escape(data.groups[part.group] ?? '')}</small></button></li>`,
              )
              .join('')}</ul>`
          : ''
      }
      ${
        files.length
          ? `<h2>${files.length.toLocaleString('en')} ${files.length === 1 ? 'file' : 'files'}</h2><ul>${shown
              .map(
                (path) =>
                  `<li><button type="button" class="ex-row is-file" data-file="${escape(path)}" title="${escape(path)}">${fileIcon(path)}<span>${escape(basename(path))}</span><small>${escape(path.split('/').slice(-3, -1).join('/'))}</small></button></li>`,
              )
              .join('')}</ul>`
          : ''
      }
      ${parts.length || files.length ? '' : '<p>Nothing matches.</p>'}`
    results.hidden = false
    treeEl.hidden = true
    if (!selected && !view) light()
  }

  on(search, 'input', () => {
    runSearch()
    remember()
  })
  on(search, 'keydown', (event: KeyboardEvent) => {
    if (event.key === 'Enter') {
      const first = results.querySelector<HTMLElement>('[data-goto], [data-file]')
      first?.click()
    } else if (event.key === 'Escape') {
      search.value = ''
      runSearch()
      remember()
      search.blur()
    }
  })

  // ---- Drag to move, two fingers to pinch. A press that barely moves is a click ----
  const pointers = new Map<number, { x: number; y: number }>()
  let dragged = false
  let pinch: { distance: number; k: number } | undefined
  const overlay = '.ex-panel, .ex-tools, .ex-views, .ex-resize'

  // Dragging the panel's edge: wider to the left, down to 20rem.
  on(handle, 'pointerdown', (event: PointerEvent) => {
    event.preventDefault()
    handle.setPointerCapture(event.pointerId)
    handle.classList.add('is-dragging')
    const move = (next: PointerEvent) => {
      const rect = stage.getBoundingClientRect()
      const width = clamp(rect.right - 12 - next.clientX, 320, rect.width - 160)
      panel.style.width = `${Math.round(width)}px`
      placeHandle()
    }
    const stop = () => {
      handle.classList.remove('is-dragging')
      handle.removeEventListener('pointermove', move)
      widths[kind()] = panel.style.width
      localStorage.setItem(widthKey, JSON.stringify(widths))
    }
    handle.addEventListener('pointermove', move)
    handle.addEventListener('pointerup', stop, { once: true })
    handle.addEventListener('pointercancel', stop, { once: true })
  })
  on(handle, 'dblclick', () => {
    delete widths[kind()]
    localStorage.setItem(widthKey, JSON.stringify(widths))
    placeHandle()
  })

  on(stage, 'pointerdown', (event: PointerEvent) => {
    if ((event.target as Element).closest(overlay)) return
    pointers.set(event.pointerId, { x: event.clientX, y: event.clientY })
    dragged = false
    const [a, b] = [...pointers.values()]
    if (a && b) pinch = { distance: Math.hypot(a.x - b.x, a.y - b.y), k: camera.k }
    fly(false)
  })

  on(window, 'pointermove', (event: PointerEvent) => {
    const last = pointers.get(event.pointerId)
    if (!last) return
    const dx = event.clientX - last.x
    const dy = event.clientY - last.y
    const [a, b] = [...pointers.values()]
    if (pinch && a && b) {
      pointers.set(event.pointerId, { x: event.clientX, y: event.clientY })
      const [p, q] = [...pointers.values()]
      if (!p || !q) return
      const distance = Math.hypot(p.x - q.x, p.y - q.y)
      const rect = stage.getBoundingClientRect()
      const target = clamp((pinch.k * distance) / pinch.distance, minZoom, maxZoom)
      zoomAt(target / camera.k, (p.x + q.x) / 2 - rect.left, (p.y + q.y) / 2 - rect.top)
      dragged = true
      return
    }
    if (!dragged && Math.hypot(dx, dy) < 4) return
    pointers.set(event.pointerId, { x: event.clientX, y: event.clientY })
    if (!dragged) {
      dragged = true
      stage.classList.add('is-dragging')
      stage.setPointerCapture?.(event.pointerId)
    }
    camera.x += dx
    camera.y += dy
    apply()
  })

  const release = (event: PointerEvent) => {
    pointers.delete(event.pointerId)
    if (pointers.size < 2) pinch = undefined
    if (!pointers.size) stage.classList.remove('is-dragging')
  }
  on(window, 'pointerup', release)
  on(window, 'pointercancel', release)

  // A trackpad scrolls the map; with Command or Control, or a pinch, it zooms.
  on(
    stage,
    'wheel',
    (event: WheelEvent) => {
      if ((event.target as Element).closest('.ex-panel')) return
      event.preventDefault()
      fly(false)
      const rect = stage.getBoundingClientRect()
      if (event.ctrlKey || event.metaKey) {
        zoomAt(Math.exp(-event.deltaY * 0.01), event.clientX - rect.left, event.clientY - rect.top)
      } else {
        camera.x -= event.deltaX
        camera.y -= event.deltaY
        apply()
      }
    },
    { passive: false },
  )

  // ---- Clicks ----
  on(root, 'click', (event: MouseEvent) => {
    const target = event.target as Element
    const actions: [string, (el: HTMLElement) => void][] = [
      ['[data-close]', () => closePanel()],
      ['[data-close-box]', (el) => closeRegion(el.dataset.closeBox ?? '')],
      ['[data-box]', (el) => !dragged && openRegion(el.dataset.box ?? '')],
      ['[data-part]', (el) => !dragged && selectPart(el.dataset.part ?? '', false)],
      ['[data-goto]', (el) => selectPart(el.dataset.goto ?? '')],
      ['[data-file]', (el) => void openFile(el.dataset.file ?? '')],
      ['[data-dir]', (el) => toggleFolder(el)],
      ['[data-view]', (el) => (el.dataset.view ? showView(el.dataset.view) : reset())],
      ['[data-zoom]', (el) => zoomCentre(Number(el.dataset.zoom) > 0 ? 1.25 : 0.8)],
      ['[data-fit]', () => fitAll()],
      ['[data-wrap]', () => setWrap(!wrapped)],
      ['[data-folder]', (el) => revealFolder(el.dataset.folder ?? '')],
      [
        '[data-code-tab]',
        (el) => {
          panel.querySelectorAll('[data-code-tab]').forEach((tab) => {
            tab.setAttribute('aria-pressed', String(tab === el))
          })
          fillCode(`view:${view}:${el.dataset.codeTab ?? '0'}`)
        },
      ],
      [
        '[data-copy]',
        (el) => {
          const code =
            (el.closest('.ex-code') ?? panel.querySelector('[data-file-body]'))?.querySelector(
              'code',
            )?.textContent ?? ''
          void navigator.clipboard?.writeText(code).then(() => {
            el.innerHTML = icons.check
            el.setAttribute('aria-label', 'Copied')
            window.setTimeout(() => {
              el.innerHTML = icons.copy
              el.setAttribute('aria-label', 'Copy')
            }, 1400)
          })
        },
      ],
    ]
    for (const [selector, run] of actions) {
      const el = target.closest<HTMLElement>(selector)
      if (el) {
        run(el)
        return
      }
    }
    // A click on the empty map closes the panel.
    if (target.closest('[data-stage]') && !target.closest(overlay) && !dragged && !panel.hidden)
      closePanel()
  })

  // ---- Keys ----
  on(document, 'keydown', (event: KeyboardEvent) => {
    const typing = (event.target as Element).closest('input, textarea, [contenteditable]')
    if (typing) return
    if (event.key === '/') {
      event.preventDefault()
      search.focus()
      return
    }
    if (event.key === 'Escape') {
      if (!panel.hidden) closePanel()
      else reset()
      return
    }
    if (event.target !== stage) return
    const step = 80
    const moves: Record<string, () => void> = {
      '+': () => zoomCentre(1.25),
      '=': () => zoomCentre(1.25),
      '-': () => zoomCentre(0.8),
      '0': () => fitAll(),
      ArrowLeft: () => (camera.x += step),
      ArrowRight: () => (camera.x -= step),
      ArrowUp: () => (camera.y += step),
      ArrowDown: () => (camera.y -= step),
    }
    const move = moves[event.key]
    if (move) {
      event.preventDefault()
      move()
      apply()
    }
  })

  const resize = new ResizeObserver(() => {
    apply()
    placeHandle()
  })
  resize.observe(stage)

  // ---- Start: from the address bar, or every box closed ----
  const params = new URLSearchParams(window.location.search)
  syncBoxes()
  fitAll(false)
  const query = params.get('q')
  if (query) {
    search.value = query
    runSearch()
  }
  const startFile = params.get('file')
  const startPart = params.get('part')
  const startView = params.get('view')
  if (startFile) void openFile(startFile)
  else if (startPart && partById.has(startPart)) selectPart(startPart)
  else if (startView && viewById.has(startView)) showView(startView)

  return () => {
    controller.abort()
    resize.disconnect()
    window.clearTimeout(flyTimer)
  }
}
