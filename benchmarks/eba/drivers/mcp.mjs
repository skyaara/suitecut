// SPDX-License-Identifier: MIT
// A small MCP client over stdio, for tools that are MCP servers: it starts the server,
// performs the handshake, and calls tools the way an agent's host does. Like such a host it
// declares its workspace (the benchmark's folder) as the one root the server may read files from.
import { spawn } from 'node:child_process'
import { dirname } from 'node:path'
import process from 'node:process'
import { createInterface } from 'node:readline'
import { clearTimeout, setTimeout } from 'node:timers'
import { fileURLToPath, pathToFileURL } from 'node:url'

import * as z from 'zod'

const workspace = dirname(dirname(fileURLToPath(import.meta.url)))

const Message = z.object({
  id: z.union([z.number(), z.string()]).optional(),
  method: z.string().optional(),
  result: z.json().optional(),
  error: z.object({ message: z.string() }).optional(),
})
const Called = z.object({
  content: z
    .array(
      z.object({
        type: z.string(),
        text: z.string().optional(),
        data: z.string().optional(),
      }),
    )
    .default([]),
  isError: z.boolean().optional(),
})
const Initialized = z.object({
  serverInfo: z.object({ name: z.string(), version: z.string() }).partial().optional(),
})

/** @typedef {z.infer<ReturnType<typeof z.json>>} Json */
/**
 * @typedef {object} McpServer
 * @property {string} version The server's name and version, from its handshake.
 * @property {number} pid The server process.
 * @property {(name: string, args?: Record<string, Json>) => Promise<string>} call Calls a tool; resolves to its text content, and throws when the tool reports an error.
 * @property {(name: string, args?: Record<string, Json>) => Promise<{ text: string, images: string[] }>} callAll Calls a tool; resolves to its text and its base64 images.
 * @property {() => Promise<string[]>} tools The names of the tools the server offers.
 * @property {() => Promise<void>} close Ends the server.
 */

/**
 * Starts an MCP server and connects to it.
 * @param {string} command The program.
 * @param {string[]} args Its arguments.
 * @param {Record<string, string>} [env] Extra environment variables.
 * @param {string} [cwd] The server's working folder, the benchmark's own by default: a server
 *   may write its files there and may only take uploads from inside it.
 * @returns {Promise<McpServer>} The connected server.
 */
export async function startMcp(command, args, env = {}, cwd = workspace) {
  const child = spawn(command, args, {
    cwd,
    stdio: ['pipe', 'pipe', 'pipe'],
    env: { ...process.env, ...env },
  })
  let stderr = ''
  child.stderr.on('data', (chunk) => (stderr = `${stderr}${String(chunk)}`.slice(-2000)))
  child.stdin.on('error', () => undefined)
  /** @type {Map<number, (reply: z.infer<typeof Message> | Error) => void>} */
  const waiting = new Map()
  let next = 1
  createInterface({ input: child.stdout, crlfDelay: Infinity }).on('line', (line) => {
    if (!line.startsWith('{')) return
    const message = Message.safeParse(JSON.parse(line))
    if (!message.success || message.data.id === undefined) return
    const { id, method } = message.data
    if (method !== undefined) {
      // A request from the server: it may ask for the roots; anything else has no answer here.
      const reply =
        method === 'roots/list'
          ? { result: { roots: [{ uri: pathToFileURL(workspace).href, name: 'workspace' }] } }
          : { error: { code: -32601, message: `Method not found: ${method}` } }
      child.stdin.write(`${JSON.stringify({ jsonrpc: '2.0', id, ...reply })}\n`)
    } else if (typeof id === 'number') {
      waiting.get(id)?.(message.data)
      waiting.delete(id)
    }
  })
  const exited = new Promise((done) => child.once('close', done))
  void exited.then((code) => {
    const gone = new Error(`${command} exited (${String(code)}): ${stderr.trim()}`)
    for (const reply of waiting.values()) reply(gone)
    waiting.clear()
  })
  /**
   * One JSON-RPC request.
   * @param {string} method The JSON-RPC method name.
   * @param {Record<string, Json>} params Its parameters.
   * @returns {Promise<Json>} The result.
   */
  const request = async (method, params) => {
    const id = next++
    /** @type {z.infer<typeof Message>} */
    const reply = await new Promise((done, fail) => {
      waiting.set(id, (message) => (message instanceof Error ? fail(message) : done(message)))
      child.stdin.write(`${JSON.stringify({ jsonrpc: '2.0', id, method, params })}\n`)
    })
    if (reply.error) throw new Error(`${method}: ${reply.error.message}`)
    return reply.result ?? null
  }
  const hello = Initialized.parse(
    await request('initialize', {
      protocolVersion: '2025-06-18',
      capabilities: { roots: {} },
      clientInfo: { name: 'eba-benchmark', version: '1' },
    }),
  )
  child.stdin.write(`${JSON.stringify({ jsonrpc: '2.0', method: 'notifications/initialized' })}\n`)
  /**
   * Calls a tool and splits its content.
   * @param {string} name The tool.
   * @param {Record<string, Json>} toolArgs Its arguments.
   * @returns {Promise<{ text: string, images: string[] }>} Its text and images.
   */
  const callAll = async (name, toolArgs = {}) => {
    const called = Called.parse(await request('tools/call', { name, arguments: toolArgs }))
    const text = called.content.map((part) => part.text ?? '').join('\n')
    if (called.isError)
      throw new Error(`${name}: ${text.replaceAll(/\s*\n\s*/gu, ' ').slice(0, 300) || 'failed'}`)
    return { text, images: called.content.flatMap((part) => (part.data ? [part.data] : [])) }
  }
  return {
    version: `${hello.serverInfo?.name ?? command} ${hello.serverInfo?.version ?? ''}`.trim(),
    pid: child.pid ?? 0,
    call: async (name, toolArgs) => (await callAll(name, toolArgs)).text,
    callAll,
    tools: async () =>
      z
        .object({ tools: z.array(z.object({ name: z.string() })) })
        .parse(await request('tools/list', {}))
        .tools.map((tool) => tool.name),
    close: async () => {
      child.stdin.end()
      const timer = setTimeout(() => child.kill('SIGKILL'), 5000)
      await exited
      clearTimeout(timer)
    },
  }
}
