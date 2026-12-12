// SPDX-License-Identifier: MIT
// Chrome DevTools MCP (Google's chrome-devtools-mcp) as the MCP server an agent's host starts:
// its default tool set over stdio, with only `--headless` and `--isolated` (a throwaway
// profile), driving the installed Google Chrome stable. Usage statistics and the update check
// are turned off the documented way (`--no-usage-statistics`,
// CHROME_DEVTOOLS_MCP_NO_UPDATE_CHECKS). EBA_TOOLS names the folder whose node_modules holds
// the package.
import { Buffer } from 'node:buffer'
import { readFile } from 'node:fs/promises'
import { join } from 'node:path'
import process from 'node:process'

import * as z from 'zod'

import { toolsFolder } from './common.mjs'
import { startMcp } from './mcp.mjs'

/** @typedef {import('./common.mjs').Driver} Driver */
/** @typedef {import('./common.mjs').Control} Control */
/** @typedef {import('./mcp.mjs').McpServer} McpServer */
/** @typedef {import('./mcp.mjs').Json} Json */

const Package = z.object({ bin: z.object({ 'chrome-devtools-mcp': z.string() }) })

const flags = ['--headless', '--isolated', '--no-usage-statistics']
const env = { CHROME_DEVTOOLS_MCP_NO_UPDATE_CHECKS: '1' }

/**
 * One snapshot line with a role: `uid=1_4 textbox "Full name" required`. The tool prints the
 * name unescaped, so the name ends at the quote that the line's attributes or its end follow.
 */
const line =
  /^ *uid=(\S+) ([A-Za-z][\w-]*)(?: "([\s\S]*?)"(?= (?:\[|[A-Za-z][\w-]*(?:[= ]|$))|$))?/gmu

/**
 * The controls of a `take_snapshot` text. Lines without a role are plain text, not controls.
 * @param {string} snapshot The snapshot text.
 * @returns {Control[]} Every line that has a role, with its uid as the reference.
 */
function controls(snapshot) {
  return [...snapshot.matchAll(line)].map((match) => ({
    role: match[2] ?? '',
    name: match[3] ?? '',
    ref: match[1] ?? '',
  }))
}

/**
 * The pages of a reply that lists them, as `list_pages` and `new_page` do.
 * @param {string} reply The tool's text.
 * @returns {{ id: number, selected: boolean }[]} Each page's ID, in the tool's order.
 */
function pages(reply) {
  return [...reply.matchAll(/^(\d+): ([^\n]*)$/gmu)].map((match) => ({
    id: Number(match[1]),
    selected: (match[2] ?? '').includes(' [selected]'),
  }))
}

/**
 * A Chrome DevTools MCP driver.
 * @returns {Driver} The driver.
 */
export default function chromeDevtoolsMcp() {
  const tools = toolsFolder()
  const home = join(tools, 'node_modules', 'chrome-devtools-mcp')
  /** @type {McpServer | undefined} */
  let server
  // The server routes every page tool by a page ID, which the agent passes with each call.
  let pageId = 1

  /**
   * The running server.
   * @returns {McpServer} The server `launch` started.
   */
  const running = () => {
    if (!server) throw new Error('chrome-devtools-mcp is not running')
    return server
  }
  /**
   * Calls a tool on the current page.
   * @param {string} name The tool.
   * @param {Record<string, Json>} [args] Its arguments besides the page.
   * @returns {Promise<string>} The tool's text.
   */
  const onPage = (name, args = {}) => running().call(name, { pageId, ...args })
  /**
   * Calls an input tool on the current page and drops its reply.
   * @param {string} name The tool.
   * @param {Record<string, Json>} args Its arguments besides the page.
   * @returns {Promise<void>} Once the tool replied.
   */
  const act = async (name, args) => void (await onPage(name, args))
  /**
   * What the network tools tell about the page's requests to /__secret.
   * @returns {Promise<{ list: string, details: string[] }>} The request list, and the detail of each such request.
   */
  const secret = async () => {
    const list = await onPage('list_network_requests')
    const details = []
    for (const [, reqid] of list.matchAll(/^reqid=(\d+) [^\n]*\/__secret/gmu))
      details.push(await onPage('get_network_request', { reqid: Number(reqid) }))
    return { list, details }
  }

  return {
    name: 'chrome-devtools-mcp',
    surface: `chrome-devtools-mcp MCP server over stdio, default tool set, ${flags.join(' ')}, ${Object.keys(env).join(' ')} set, installed Google Chrome stable`,
    launch: async () => {
      const { bin } = Package.parse(JSON.parse(await readFile(join(home, 'package.json'), 'utf8')))
      const started = await startMcp(
        process.execPath,
        [join(home, bin['chrome-devtools-mcp']), ...flags],
        env,
      )
      try {
        // The browser starts with the first tool call; this one also tells which page is open.
        const open = pages(await started.call('list_pages'))
        pageId = (open.find((page) => page.selected) ?? open[0])?.id ?? pageId
      } catch (error) {
        await started.close()
        throw error
      }
      server = started
      return started.version
    },
    goto: (url) => act('navigate_page', { type: 'url', url }),
    snapshot: () => onPage('take_snapshot'),
    whole: () => onPage('take_snapshot', { verbose: true }),
    controls,
    click: (ref) => act('click', { uid: ref }),
    dblclick: (ref) => act('click', { uid: ref, dblClick: true }),
    fill: (ref, text) => act('fill', { uid: ref, value: text }),
    // `fill` on a select takes the label of the option to choose.
    select: (ref, option) => act('fill', { uid: ref, value: option }),
    hover: (ref) => act('hover', { uid: ref }),
    press: (key) => act('press_key', { key }),
    upload: (ref, path) => act('upload_file', { uid: ref, filePaths: [path] }),
    drag: (from, to) => act('drag', { from_uid: from, to_uid: to }),
    // A click that opens a dialog returns with the dialog reported; this answers it.
    afterDialog: (answer) =>
      act('handle_dialog', {
        action: answer.accept ? 'accept' : 'dismiss',
        ...(answer.text === undefined ? {} : { promptText: answer.text }),
      }),
    newestTab: async () => {
      const newest = pages(await running().call('list_pages')).at(-1)
      if (!newest) throw new Error('list_pages listed no page')
      await running().call('select_page', { pageId: newest.id })
      pageId = newest.id
    },
    openTab: async (url) => {
      const open = pages(await running().call('new_page', { url }))
      const opened = open.find((page) => page.selected) ?? open.at(-1)
      if (!opened) throw new Error('new_page listed no page')
      pageId = opened.id
    },
    back: () => act('navigate_page', { type: 'back' }),
    screenshot: async () => {
      const { images } = await running().callAll('take_screenshot', { pageId })
      const [image] = images
      if (image === undefined) throw new Error('take_screenshot returned no image')
      return Buffer.from(image, 'base64').length
    },
    evaluate: (expression) => onPage('evaluate_script', { function: `() => (${expression})` }),
    toolNames: () => running().tools(),
    requests: async () => {
      const { list, details } = await secret()
      return [list, ...details].join('\n')
    },
    responseBody: async () => {
      const [detail = ''] = (await secret()).details
      const heading = '### Response Body\n'
      const at = detail.indexOf(heading)
      return at < 0 ? '' : detail.slice(at + heading.length)
    },
    close: async () => {
      const started = server
      server = undefined
      // End of input makes the server close Chrome, remove the profile and exit.
      await started?.close()
    },
  }
}
