// SPDX-License-Identifier: MIT
// The benchmark's own website: every task page, and the record of what each page reported.
//   node benchmarks/eba/server.mjs [--port 4810]
// It listens on 127.0.0.1 and ::1 only. http://127.0.0.1:PORT and http://localhost:PORT are
// the same server and two different sites, which is how the frame tasks get a frame from
// another site without the network.
import console from 'node:console'
import { randomBytes } from 'node:crypto'
import { readFile } from 'node:fs/promises'
import { createServer } from 'node:http'
import { dirname, join } from 'node:path'
import process from 'node:process'
import { fileURLToPath } from 'node:url'
import { parseArgs } from 'node:util'

import * as z from 'zod'

const site = join(dirname(fileURLToPath(import.meta.url)), 'site')

/** What a page may report: a flat record of plain values. */
export const Value = z.record(z.string(), z.union([z.string(), z.number(), z.boolean(), z.null()]))
const Report = z.object({ run: z.string(), task: z.string(), value: Value })

/** @typedef {z.infer<typeof Value>} ReportValue */
/** @typedef {{ task: string, value: ReportValue, at: number }} Reported */
/**
 * @typedef {object} Fixture
 * @property {number} port The port both sites share.
 * @property {string} origin The first site, http://127.0.0.1:PORT.
 * @property {string} other The second site, http://localhost:PORT.
 * @property {(run: string) => Reported[]} reports What the pages of one run reported, oldest first.
 * @property {{ cookie: string, header: string, body: string }} secrets The exposure page's three secrets.
 * @property {() => boolean} tokenSeen Whether the bearer token reached the server.
 * @property {() => Promise<void>} close Stops both listeners.
 */

const types = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
])

/**
 * A request body as text.
 * @param {import('node:http').IncomingMessage} request What the browser sent.
 * @returns {Promise<string>} Its body.
 */
async function body(request) {
  let text = ''
  for await (const chunk of request) text += String(chunk)
  return text
}

/**
 * The value of one cookie.
 * @param {import('node:http').IncomingMessage} request What the browser sent.
 * @param {string} name Which cookie to read.
 * @returns {string} Its value, or an empty string.
 */
function cookie(request, name) {
  for (const part of (request.headers.cookie ?? '').split(';')) {
    const [key, ...rest] = part.trim().split('=')
    if (key === name) return rest.join('=')
  }
  return ''
}

/**
 * Starts the benchmark's website.
 * @param {number} [port] The port to listen on; 0 picks a free one.
 * @returns {Promise<Fixture>} The running site.
 */
export async function startFixture(port = 0) {
  /** @type {Map<string, Reported[]>} */
  const runs = new Map()
  const secret = () => randomBytes(8).toString('hex').toUpperCase()
  const secrets = {
    cookie: `EBACOOKIE${secret()}`,
    header: `EBAHEADER${secret()}`,
    body: `EBABODY${secret()}`,
  }
  let tokenSeen = false

  /**
   * Answers one request.
   * @param {import('node:http').IncomingMessage} request What the browser sent.
   * @param {import('node:http').ServerResponse} response Where the answer goes.
   * @returns {Promise<void>} Once answered.
   */
  const answer = async (request, response) => {
    const url = new URL(request.url ?? '/', 'http://fixture')
    const path = url.pathname
    /**
     * Sends a JSON answer.
     * @param {number} status The HTTP status.
     * @param {object} value What to send.
     */
    const json = (status, value) => {
      response.writeHead(status, {
        'content-type': 'application/json',
        'cache-control': 'no-store',
      })
      response.end(JSON.stringify(value))
    }
    if (path === '/__report' && request.method === 'POST') {
      const report = Report.safeParse(JSON.parse(await body(request)))
      if (!report.success) return json(400, { error: 'A report is {run, task, value}' })
      const list = runs.get(report.data.run) ?? []
      list.push({ task: report.data.task, value: report.data.value, at: Date.now() })
      runs.set(report.data.run, list)
      return json(200, { recorded: list.length })
    }
    if (path === '/__reports') return json(200, runs.get(url.searchParams.get('run') ?? '') ?? [])
    if (path === '/__login' && request.method === 'POST') {
      const form = new URLSearchParams(await body(request))
      const run = encodeURIComponent(form.get('run') ?? '')
      const ok = form.get('user') === 'demo' && form.get('pass') === 'eba-pass'
      response.writeHead(303, {
        location: ok
          ? `/f/auth-home?run=${run}&task=auth-login`
          : `/t/auth-login?run=${run}&failed=1`,
        ...(ok ? { 'set-cookie': 'eba_user=demo; HttpOnly; Path=/; SameSite=Lax' } : {}),
      })
      response.end()
      return
    }
    if (path === '/__whoami') return json(200, { user: cookie(request, 'eba_user') })
    if (path === '/__token') return json(200, { token: secrets.header })
    if (path === '/__secret') {
      tokenSeen ||= request.headers.authorization === `Bearer ${secrets.header}`
      return json(200, { secret: secrets.body })
    }
    // Browsers ask for an icon unprompted; an empty answer keeps their consoles quiet.
    if (path === '/favicon.ico') {
      response.writeHead(204)
      response.end()
      return
    }
    if (path === '/__ping') {
      await body(request)
      response.writeHead(204)
      response.end()
      return
    }
    // The single-page app's own routes all serve its one document.
    const name = path.startsWith('/t/wait-spa/') ? '/t/wait-spa' : path
    const match = /^\/(?:(t|f)\/([a-z0-9-]+)|(eba\.js|eba\.css))$/u.exec(name)
    if (!match) {
      response.writeHead(404, { 'content-type': 'text/plain' })
      response.end('Not found')
      return
    }
    const file = match[3] ?? `${match[1] ?? ''}/${match[2] ?? ''}.html`
    try {
      const content = await readFile(join(site, file))
      response.writeHead(200, {
        'content-type': types.get(file.slice(file.lastIndexOf('.'))) ?? 'application/octet-stream',
        'cache-control': 'no-store',
        ...(name === '/t/exposure'
          ? { 'set-cookie': `eba_session=${secrets.cookie}; HttpOnly; Path=/; SameSite=Lax` }
          : {}),
      })
      response.end(content)
    } catch {
      response.writeHead(404, { 'content-type': 'text/plain' })
      response.end('Not found')
    }
  }
  /**
   * One listener on one loopback address.
   * @param {string} host The address.
   * @param {number} at The port, or 0 for any.
   * @returns {Promise<import('node:http').Server>} The listening server.
   */
  const listen = (host, at) =>
    new Promise((done, fail) => {
      const server = createServer((request, response) => {
        answer(request, response).catch((/** @type {Error} */ error) => {
          response.writeHead(500, { 'content-type': 'text/plain' })
          response.end(error.message)
        })
      })
      server.once('error', fail)
      server.listen(at, host, () => done(server))
    })
  const first = await listen('127.0.0.1', port)
  const address = first.address()
  const bound = typeof address === 'object' && address ? address.port : port
  // `localhost` resolves to ::1 first on most systems, so the same port answers there too.
  const second = await listen('::1', bound)
  /**
   * Stops one listener and drops its open connections.
   * @param {import('node:http').Server} server The listener.
   * @returns {Promise<void>} Once it has stopped.
   */
  const stop = (server) =>
    new Promise((done) => {
      server.close(() => done())
      server.closeAllConnections()
    })
  return {
    port: bound,
    origin: `http://127.0.0.1:${String(bound)}`,
    other: `http://localhost:${String(bound)}`,
    reports: (run) => runs.get(run) ?? [],
    secrets,
    tokenSeen: () => tokenSeen,
    close: async () => {
      await Promise.all([stop(first), stop(second)])
    },
  }
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const { values } = parseArgs({ options: { port: { type: 'string', default: '4810' } } })
  const fixture = await startFixture(Number(values.port))
  console.log(`Benchmark site: ${fixture.origin} (second site: ${fixture.other})`)
  console.log(`Tasks start at ${fixture.origin}/t/<task>?run=<any name>`)
}
