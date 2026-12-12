// Lists the repository's files at build time, for the codebase explorer.
// The site builds inside the repository, so the root is the nearest folder
// above the working directory that holds `native/` and `site/`. The list comes
// from git, so only committed files appear; without git it walks the folders.
// Outside a checkout every list is empty and the explorer shows no counts.
import { execFileSync } from 'node:child_process'
import { existsSync, readdirSync } from 'node:fs'
import { dirname, join, relative, sep } from 'node:path'

function findRoot(start: string): string | undefined {
  let folder = start
  for (;;) {
    if (existsSync(join(folder, 'native')) && existsSync(join(folder, 'site'))) return folder
    const parent = dirname(folder)
    if (parent === folder) return undefined
    folder = parent
  }
}

const root = findRoot(process.cwd())
const skipped = new Set(['node_modules', 'dist', '.astro', 'build'])

function walk(folder: string, out: string[]) {
  for (const entry of readdirSync(folder, { withFileTypes: true })) {
    if (entry.name.startsWith('.') || skipped.has(entry.name)) continue
    const full = join(folder, entry.name)
    if (entry.isDirectory()) walk(full, out)
    else if (entry.isFile())
      out.push(
        relative(root ?? '', full)
          .split(sep)
          .join('/'),
      )
  }
}

function list(): string[] {
  if (!root) return []
  try {
    const out = execFileSync('git', ['ls-files', '-z'], { cwd: root, encoding: 'utf8' })
    const files = out.split('\0').filter((file) => file && existsSync(join(root, file)))
    if (files.length) return files.sort()
  } catch {
    // Not a git checkout: walk the folders instead.
  }
  const files: string[] = []
  walk(root, files)
  return files.sort()
}

/** Every file in the repository, relative to the root, sorted. */
export const allFiles: readonly string[] = list()

/** Every file under each path (a file or a folder), relative to the root, sorted. */
export function repoFiles(paths: readonly string[]): string[] {
  const found = new Set<string>()
  for (const path of paths) {
    const folder = path.endsWith('/') ? path : `${path}/`
    for (const file of allFiles) if (file === path || file.startsWith(folder)) found.add(file)
  }
  return [...found].sort()
}
