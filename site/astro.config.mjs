import process from 'node:process'

import { defineConfig } from 'astro/config'

export default defineConfig({
  output: 'static',
  site: process.env.SUITECUT_SITE_URL ?? 'https://suitecut.dev',
  base: process.env.SUITECUT_SITE_BASE ?? '/',
  trailingSlash: 'never',
  // Keep the space between text and an inline element that starts the next source line.
  compressHTML: false,
  devToolbar: {
    enabled: false,
  },
  build: {
    // docs.html, not docs/index.html: Cloudflare Pages serves it at /docs and redirects /docs/ there.
    format: 'file',
  },
})
