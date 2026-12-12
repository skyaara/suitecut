// SPDX-License-Identifier: MIT
// Every tool the benchmark can drive, by the name used on the command line and in results.
import agentBrowser from './agent-browser.mjs'
import browserUse from './browser-use.mjs'
import chromeDevtoolsMcp from './chrome-devtools-mcp.mjs'
import playwrightMcp from './playwright-mcp.mjs'
import suitecut from './suitecut.mjs'

/** @type {Record<string, (() => import('./common.mjs').Driver) | undefined>} */
export const drivers = {
  suitecut,
  'playwright-mcp': playwrightMcp,
  'chrome-devtools-mcp': chromeDevtoolsMcp,
  'agent-browser': agentBrowser,
  'browser-use': browserUse,
}
