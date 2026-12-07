// File and folder icons for the codebase explorer, from the Material Icon Theme
// (material-icon-theme on npm, MIT). Icons are matched at build time the way
// the theme does it in an editor: the file's own name first, then its longest
// extension, then the plain file icon; folders by their own name. Only the
// icons in use go to the page, as one sprite of <symbol>s.
import { readFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { dirname, join } from 'node:path'

interface Manifest {
  file: string
  folder: string
  folderExpanded: string
  fileNames: Record<string, string>
  fileExtensions: Record<string, string>
  folderNames: Record<string, string>
  folderNamesExpanded: Record<string, string>
  light: { fileNames?: Record<string, string>; fileExtensions?: Record<string, string> }
}

const require = createRequire(join(process.cwd(), 'package.json'))
const home = dirname(require.resolve('material-icon-theme/package.json'))
const manifest = JSON.parse(
  readFileSync(join(home, 'dist', 'material-icons.json'), 'utf8'),
) as Manifest

// The site is light, so the theme's light variants win where it has them.
const fileNames = { ...manifest.fileNames, ...manifest.light.fileNames }
const fileExtensions = { ...manifest.fileExtensions, ...manifest.light.fileExtensions }

function fileIcon(path: string): string {
  const lower = path.toLowerCase()
  const name = lower.slice(lower.lastIndexOf('/') + 1)
  const byName = fileNames[name]
  if (byName) return byName
  const dots = name.split('.')
  for (let i = 1; i < dots.length; i++) {
    const icon = fileExtensions[dots.slice(i).join('.')]
    if (icon) return icon
  }
  return manifest.file
}

function folderIcons(name: string): [string, string] {
  const lower = name.toLowerCase()
  return [
    manifest.folderNames[lower] ?? manifest.folder,
    manifest.folderNamesExpanded[lower] ?? manifest.folderExpanded,
  ]
}

/** One icon per file, and a closed and an open icon per folder, as indexes into `names`. */
export interface IconIndex {
  names: string[]
  files: number[]
  folders: Record<string, [number, number]>
}

export function iconIndex(files: readonly string[]): IconIndex {
  const names: string[] = []
  const slot = new Map<string, number>()
  const id = (name: string) => {
    let index = slot.get(name)
    if (index === undefined) {
      index = names.length
      names.push(name)
      slot.set(name, index)
    }
    return index
  }
  const folders: Record<string, [number, number]> = {}
  for (const file of files) {
    const parts = file.split('/')
    for (let i = 1; i < parts.length; i++) {
      const path = parts.slice(0, i).join('/')
      if (folders[path]) continue
      const [closed, open] = folderIcons(parts[i - 1] ?? '')
      folders[path] = [id(closed), id(open)]
    }
  }
  return { names, files: files.map((file) => id(fileIcon(file))), folders }
}

/** The named icons as hidden <symbol>s, each `mi-<name>`, ids inside made unique. */
export function iconSprite(names: readonly string[]): string {
  const symbols = names.map((name) => {
    const svg = readFileSync(join(home, 'icons', `${name}.svg`), 'utf8')
    const viewBox = /viewBox="([^"]+)"/.exec(svg)?.[1] ?? '0 0 32 32'
    const inner = svg
      .replace(/^[\s\S]*?<svg[^>]*>/, '')
      .replace(/<\/svg>\s*$/, '')
      .replaceAll(/\bid="([^"]+)"/g, `id="mi-${name}-$1"`)
      .replaceAll(/url\(#([^)]+)\)/g, `url(#mi-${name}-$1)`)
      .replaceAll(/href="#([^"]+)"/g, `href="#mi-${name}-$1"`)
    return `<symbol id="mi-${name}" viewBox="${viewBox}">${inner}</symbol>`
  })
  return `<svg width="0" height="0" style="position:absolute" aria-hidden="true">${symbols.join('')}</svg>`
}
