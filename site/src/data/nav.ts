// The documentation's pages, in reading order. The page list, and the previous and next
// links under each page, are built from this.

export interface DocsPage {
  readonly key: string
  readonly label: string
  readonly href: string
}

export interface DocsGroup {
  readonly title: string
  readonly pages: readonly DocsPage[]
}

export const docsNav: readonly DocsGroup[] = [
  {
    title: 'Start',
    pages: [
      { key: 'overview', label: 'Getting started', href: '/docs' },
      { key: 'how-it-works', label: 'How it works', href: '/docs/how-it-works' },
    ],
  },
  {
    title: 'Guides',
    pages: [
      { key: 'agents', label: 'Agents and MCP', href: '/docs/agents' },
      { key: 'recording', label: 'Recording and streaming', href: '/docs/recording' },
      { key: 'embedding', label: 'Embedding', href: '/docs/embedding' },
    ],
  },
  {
    title: 'Reference',
    pages: [
      { key: 'examples', label: 'Examples', href: '/examples' },
      { key: 'opt-ins', label: 'Opt-ins', href: '/docs/opt-ins' },
      { key: 'performance', label: 'Performance', href: '/docs/performance' },
    ],
  },
]

export type DocsKey =
  | 'overview'
  | 'how-it-works'
  | 'agents'
  | 'recording'
  | 'embedding'
  | 'examples'
  | 'opt-ins'
  | 'performance'

export const docsPages: readonly DocsPage[] = docsNav.flatMap((group) => group.pages)
