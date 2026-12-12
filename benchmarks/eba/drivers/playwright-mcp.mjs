// SPDX-License-Identifier: MIT
// Microsoft's Playwright MCP over stdio, as an agent's host starts it: the default tool set
// (no --caps) with --headless and --isolated, and its default browser, the installed Google
// Chrome. The snapshot is the text of browser_snapshot, and every action is one of the
// server's own tools, given the ref that snapshot printed. EBA_TOOLS names the folder whose
// node_modules holds @playwright/mcp.
import { Buffer } from 'node:buffer'
import { execFile } from 'node:child_process'
import { readFile } from 'node:fs/promises'
import { join } from 'node:path'
import process from 'node:process'
import { promisify } from 'node:util'

import * as z from 'zod'

import { outline, toolsFolder, within } from './common.mjs'
import { startMcp } from './mcp.mjs'

/** @typedef {import('./common.mjs').Driver} Driver */
/** @typedef {import('./mcp.mjs').McpServer} McpServer */
/** @typedef {import('./mcp.mjs').Json} Json */

const Package = z.object({ version: z.string() })

/** The options the server is started with, after the path of its cli.js. */
const OPTIONS = ['--headless', '--isolated']
/** The accessibility tree inside a browser_snapshot reply. */
const TREE = /^```yaml\n([\s\S]*?)\n```$/mu
/** A node whose YAML key is quoted, as it is when the name holds a colon. */
const QUOTED = /^(\s*- )'((?:[^'\n]|'')*)'(?=:|$)/gmu
/** One node with a ref: its role, its quoted name, then its attributes up to the ref. */
const NODE =
  /^\s*- ([\w-]+)(?: "((?:[^"\\]|\\.)*)")?(?: \[[\w-]+(?:=[^\]\n]*)?\])*? \[ref=([A-Za-z0-9_-]+)\]/gmu
/** One tab in the reply of browser_tabs. */
const TAB = /^- (\d+):/gmu
/** How long browser_close may take before the server is ended without it. */
const CLOSE_MS = 5000

/**
 * The processes one process started and that still run.
 * @param {number} parent The process that started them.
 * @returns {Promise<number[]>} Their process ids.
 */
async function children(parent) {
  try {
    const { stdout } = await promisify(execFile)('pgrep', ['-P', String(parent)])
    return stdout.split('\n').filter(Boolean).map(Number)
  } catch {
    // pgrep fails when the process has no children.
    return []
  }
}

/**
 * A Playwright MCP driver.
 * @returns {Driver} The driver.
 */
export default function playwrightMcp() {
  const tools = toolsFolder()
  const home = join(tools, 'node_modules', '@playwright', 'mcp')
  /** @type {McpServer | undefined} */
  let server

  /**
   * Calls one of the server's tools.
   * @param {string} tool The tool's name.
   * @param {Record<string, Json>} [args] Its arguments.
   * @returns {Promise<string>} The text of its reply.
   */
  const call = async (tool, args = {}) => {
    if (!server) throw new Error('Playwright MCP is not running')
    return server.call(tool, args)
  }
  /**
   * Calls a tool whose reply is not needed.
   * @param {string} tool The tool's name.
   * @param {Record<string, Json>} [args] Its arguments.
   * @returns {Promise<void>} Once the tool has replied.
   */
  const act = async (tool, args = {}) => void (await call(tool, args))
  /**
   * The number browser_network_requests gives the page's request to /__secret.
   * @param {string} listed The reply of browser_network_requests.
   * @returns {number} The request's index.
   */
  const secret = (listed) => {
    const index = /^(\d+)\. [^\n]*\/__secret/mu.exec(listed)?.[1]
    if (index === undefined) throw new Error('No request to /__secret in browser_network_requests')
    return Number(index)
  }

  return {
    name: 'playwright-mcp',
    surface: `@playwright/mcp cli.js ${OPTIONS.join(' ')}, stdio MCP, default tool set (no --caps), default browser (installed Google Chrome)`,
    launch: async () => {
      const { version } = Package.parse(
        JSON.parse(await readFile(join(home, 'package.json'), 'utf8')),
      )
      server = await startMcp(process.execPath, [join(home, 'cli.js'), ...OPTIONS])
      // The server starts its browser with the first tool call.
      await act('browser_navigate', { url: 'about:blank' })
      return `@playwright/mcp ${version} (${server.version})`
    },
    goto: (url) => act('browser_navigate', { url }),
    snapshot: () => call('browser_snapshot'),
    controls: (snapshot) => {
      const tree = TREE.exec(snapshot)?.[1] ?? ''
      return outline(
        tree.replace(
          QUOTED,
          (_, /** @type {string} */ lead, /** @type {string} */ key) =>
            `${lead}${key.replaceAll("''", "'")}`,
        ),
        NODE,
      )
    },
    click: (ref) => act('browser_click', { target: ref }),
    dblclick: (ref) => act('browser_click', { target: ref, doubleClick: true }),
    // browser_type replaces the content, and also sets sliders and date fields.
    fill: (ref, text) => act('browser_type', { target: ref, text }),
    select: (ref, option) => act('browser_select_option', { target: ref, values: [option] }),
    hover: (ref) => act('browser_hover', { target: ref }),
    press: (key) => act('browser_press_key', { key }),
    upload: async (ref, path) => {
      // The click opens a file chooser, which the server holds until browser_file_upload.
      await act('browser_click', { target: ref })
      await act('browser_file_upload', { paths: [path] })
    },
    drag: (from, to) => act('browser_drag', { startTarget: from, endTarget: to }),
    // The click that opens a dialog replies with it as modal state; this tool answers it.
    afterDialog: (answer) =>
      act('browser_handle_dialog', {
        accept: answer.accept,
        ...(answer.text === undefined ? {} : { promptText: answer.text }),
      }),
    newestTab: async () => {
      const listed = await call('browser_tabs', { action: 'list' })
      const newest = Math.max(...[...listed.matchAll(TAB)].map((tab) => Number(tab[1])))
      await act('browser_tabs', { action: 'select', index: newest })
    },
    openTab: (url) => act('browser_tabs', { action: 'new', url }),
    back: () => act('browser_navigate_back'),
    screenshot: async () => {
      if (!server) throw new Error('Playwright MCP is not running')
      const { images } = await server.callAll('browser_take_screenshot', { scale: 'css' })
      const [image] = images
      if (image === undefined) throw new Error('browser_take_screenshot returned no image')
      return Buffer.from(image, 'base64').length
    },
    evaluate: (expression) => call('browser_evaluate', { function: `() => (${expression})` }),
    toolNames: async () => {
      if (!server) throw new Error('Playwright MCP is not running')
      return server.tools()
    },
    // The default tool set has no cookie tool, but it has one that runs Playwright code, and
    // the browser context's cookies are one call away there.
    cookies: () =>
      call('browser_run_code_unsafe', {
        code: 'async (page) => JSON.stringify(await page.context().cookies())',
      }),
    requests: async () => {
      const listed = await call('browser_network_requests', { static: true })
      const detail = await call('browser_network_request', { index: secret(listed) })
      return `${listed}\n${detail}`
    },
    responseBody: async () => {
      const listed = await call('browser_network_requests', { static: false })
      return call('browser_network_request', { index: secret(listed), part: 'response-body' })
    },
    close: async () => {
      const running = server
      if (!running) return
      server = undefined
      // browser_close ends the browser; the end of input then ends the server.
      await within(running.call('browser_close'), CLOSE_MS, 'browser_close').catch(() => undefined)
      const left = await children(running.pid)
      await running.close()
      // A browser that outlived both would be an orphan, so it is ended here.
      for (const pid of left) {
        try {
          process.kill(pid, 'SIGKILL')
        } catch {
          // It ended with the server.
        }
      }
    },
  }
}
