import { createReadStream, createWriteStream } from 'node:fs'
import { stripTypeScriptTypes } from 'node:module'
import { createInterface } from 'node:readline'
import { createContext, Script } from 'node:vm'
import { nativeBridge } from './native_bridge.mjs'

const nonce = process.env.DUNLIN_WORKER_NONCE
const native = nativeBridge()
if (!native.available || !/^[a-f0-9]{64}$/.test(nonce ?? '')) throw Error('PTC owner required')
process.chdir(process.env.HOME)
process.umask(0o077)

const method = 'ptc.run'
const frameLimit = 65536
const object = value => value !== null && typeof value === 'object' && !Array.isArray(value)
const positive = (value, limit) => Number.isSafeInteger(value) && value > 0 && value <= limit
// Explicit streams support both native sockets and guest Virtio sockets.
const rpcInput = createReadStream(null, { fd: 0, autoClose: false })
const rpcOutput = createWriteStream(null, { fd: 1, autoClose: false })
const write = value => rpcOutput.write(JSON.stringify(value) + '\n')
const bytes = value => Buffer.byteLength(JSON.stringify(value))
const projection = (value, output, calls, error) => error === undefined
  ? { value, output, stopReason: 'completed', calls }
  : { value, output, stopReason: 'error', error, calls }
const minimumOutput = calls => bytes(projection(null, [], calls, 'cancelled'))

function initialize(init) {
  if (!object(init) || typeof init.code !== 'string' || !init.code.trim() ||
      Buffer.byteLength(init.code) > frameLimit || !Array.isArray(init.tools) || init.tools.length > 256 ||
      !object(init.limits) || !positive(init.limits.maxCalls, 256) ||
      !positive(init.limits.maxOutputBytes, frameLimit) ||
      init.limits.maxOutputBytes < minimumOutput(init.limits.maxCalls) ||
      !positive(init.limits.syncTimeoutMs, 5000))
    throw Error('Invalid PTC initialization')
  const names = new Set()
  for (const tool of init.tools) {
    if (!object(tool) || typeof tool.name !== 'string' || !/^[A-Za-z_][A-Za-z0-9_.-]{0,127}$/.test(tool.name) ||
        tool.name === 'run_code' || tool.name === 'workflow' || names.has(tool.name) ||
        typeof tool.description !== 'string' || !object(tool.parameters))
      throw Error('Invalid PTC tool definition')
    names.add(tool.name)
  }
  if (init.parallelReads !== undefined && (!Array.isArray(init.parallelReads) ||
      init.parallelReads.length > names.size || init.parallelReads.some(name => !names.has(name))))
    throw Error('Invalid PTC parallel read catalog')
  return names
}

// Compile this function in the guest realm. Only primitive strings cross the
// dispatcher boundary. The host dispatcher is kept in closures, off globals.
function setupSdk(global) {
  const dispatch = global.__dunlinDispatch
  const dispatchPair = global.__dunlinDispatchPair
  const encode = JSON.stringify
  const decode = JSON.parse
  const names = decode(global.__dunlinNames)
  const parallel = decode(global.__dunlinParallelReads)
  const reserveOutput = global.__dunlinReserveOutput
  delete global.__dunlinDispatch
  delete global.__dunlinDispatchPair
  delete global.__dunlinNames
  delete global.__dunlinParallelReads
  delete global.__dunlinReserveOutput

  const create = Object.create, freeze = Object.freeze, define = Object.defineProperty, has = Object.hasOwn
  const keys = Reflect.ownKeys, descriptor = Object.getOwnPropertyDescriptor
  const prototype = Object.getPrototypeOf, setPrototype = Object.setPrototypeOf
  const objectPrototype = Object.prototype, arrayPrototype = Array.prototype
  const isArray = Array.isArray, finite = Number.isFinite, same = Object.is
  const Failure = Error
  const GuestPromise = Promise
  const ready = GuestPromise.resolve()
  define(ready, 'constructor', { value: undefined })
  const nextMicrotask = Function.prototype.call.bind(GuestPromise.prototype.then, ready)
  const wellFormed = Function.prototype.call.bind(String.prototype.isWellFormed)
  const includes = Function.prototype.call.bind(String.prototype.includes)

  function snapshot(value, depth = 0) {
    if (value === null || typeof value === 'boolean') return value
    if (typeof value === 'string' && wellFormed(value) && !includes(value, '\0')) return value
    if (typeof value === 'number' && finite(value) && !same(value, -0)) return value
    if (depth >= 64 || value === null || typeof value !== 'object') throw new Failure('Lossless JSON required')
    const own = keys(value)
    if (own.length > 65536) throw new Failure('JSON value exceeds bounds')
    if (isArray(value)) {
      const length = descriptor(value, 'length')?.value
      if (prototype(value) !== arrayPrototype || own.length !== length + 1)
        throw new Failure('Lossless JSON array required')
      const result = setPrototype([], null)
      for (let index = 0; index < length; index++) {
        const item = descriptor(value, index)
        if (!item?.enumerable || !has(item, 'value')) throw new Failure('Lossless JSON array required')
        result[index] = snapshot(item.value, depth + 1)
      }
      return result
    }
    const original = prototype(value)
    if (original !== null && original !== objectPrototype) throw new Failure('Lossless JSON object required')
    const result = create(null)
    for (let index = 0; index < own.length; index++) {
      const key = own[index]
      const item = descriptor(value, key)
      if (typeof key !== 'string' || !wellFormed(key) || includes(key, '\0') ||
          !item?.enumerable || !has(item, 'value'))
        throw new Failure('Lossless JSON object required')
      result[key] = snapshot(item.value, depth + 1)
    }
    return result
  }

  const readNames = create(null)
  for (let index = 0; index < parallel.length; index++) readNames[parallel[index]] = true
  let pendingRead
  function flushRead() {
    const item = pendingRead
    pendingRead = undefined
    if (item) item.resolve(dispatch(item.name, item.encoded))
  }
  function readTogether(name, encoded) {
    return new GuestPromise(resolve => {
      const first = pendingRead
      if (first) {
        pendingRead = undefined
        const pair = decode(dispatchPair(first.name, first.encoded, name, encoded))
        first.resolve(pair[0])
        resolve(pair[1])
      } else {
        const item = { name, encoded, resolve }
        pendingRead = item
        nextMicrotask(() => { if (pendingRead === item) flushRead() })
      }
    })
  }
  const tools = create(null)
  for (let index = 0; index < names.length; index++) {
    const name = names[index]
    const invoke = async (args = {}) => {
      const clean = snapshot(args)
      if (clean === null || typeof clean !== 'object' || isArray(clean))
        throw new Failure('Tool arguments must be a JSON object')
      const encoded = encode(clean)
      let raw
      if (readNames[name]) raw = await readTogether(name, encoded)
      else {
        flushRead()
        raw = dispatch(name, encoded)
      }
      const reply = decode(raw)
      if (reply.status === 'completed') return reply.value
      const error = new Failure(reply.error)
      define(error, 'status', { value: reply.status, enumerable: true })
      throw error
    }
    define(tools, name, { value: freeze(invoke), enumerable: true })
  }

  const output = setPrototype([], null)
  const inspect = (...values) => {
    flushRead()
    for (let index = 0; index < values.length; index++) {
      const value = snapshot(values[index])
      const text = typeof value === 'string' ? value : encode(value)
      const entry = create(null)
      entry.type = 'text'
      entry.text = text
      if (!reserveOutput(encode(entry))) throw new Failure('Program output exceeds budget')
      output[output.length] = entry
    }
  }
  define(global, 'tools', { value: freeze(tools) })
  define(global, 'inspect', { value: freeze(inspect) })
  return value => {
    const result = create(null)
    result.value = value === undefined ? null : snapshot(value)
    result.output = output
    return encode(result)
  }
}

const bootstrap = new Script(`(${setupSdk.toString()})(globalThis)`, { filename: 'ptc-sdk.js' })

async function run(init, names) {
  const { maxCalls, maxOutputBytes, syncTimeoutMs } = init.limits
  let calls = 0
  let stopped
  let inspected = 0
  const inspectBudget = maxOutputBytes - minimumOutput(maxCalls)
  function reserveOutput(encoded) {
    if (stopped) return false
    const size = Buffer.byteLength(encoded) + (inspected ? 1 : 0)
    if (size > inspectBudget - inspected) {
      stopped = 'budget'
      return false
    }
    inspected += size
    return true
  }
  function settle(value, output, message) {
    const result = projection(message === undefined ? value : null, output, calls, message)
    if (bytes(result) <= maxOutputBytes) return result
    return projection(null, output, calls, stopped ?? 'budget')
  }
  const error = (status, message) => JSON.stringify({ status, error: message })
  function nestedReply(result) {
    if (!object(result) || typeof result.status !== 'string') throw Error('Invalid nested receipt')
    if (result.status === 'completed' && Object.hasOwn(result, 'value')) return JSON.stringify(result)
    if (result.status === 'unknown' || result.status === 'cancelled') stopped = result.status
    return error(result.status, typeof result.error === 'string' ? result.error : 'Nested tool failed')
  }
  function dispatch(name, encoded) {
    if (stopped) return error(stopped, 'The owner stopped nested tool dispatch')
    if (!names.has(name)) return error('denied', 'Tool unavailable in this program')
    if (calls >= maxCalls) return error('budget', 'Nested tool call budget exhausted')
    if (Buffer.byteLength(encoded) > frameLimit) return error('invalid_arguments', 'Tool arguments exceed budget')
    try {
      const reply = native.call('ptc.invoke', { call: ++calls, name, arguments: JSON.parse(encoded) })
      if (reply?.ok !== true) throw Error('Invalid nested receipt')
      return nestedReply(reply.data)
    } catch {
      stopped = 'unknown'
      return error(stopped, 'Nested tool receipt unavailable')
    }
  }
  function dispatchPair(first, firstArgs, second, secondArgs) {
    if (stopped || calls + 2 > maxCalls || !names.has(first) || !names.has(second) ||
        Buffer.byteLength(firstArgs) > frameLimit || Buffer.byteLength(secondArgs) > frameLimit)
      return JSON.stringify([dispatch(first, firstArgs), dispatch(second, secondArgs)])
    try {
      const reply = native.call('ptc.invoke_pair', { calls: [
        { call: ++calls, name: first, arguments: JSON.parse(firstArgs) },
        { call: ++calls, name: second, arguments: JSON.parse(secondArgs) },
      ] })
      if (reply?.ok !== true || !Array.isArray(reply.data) || reply.data.length !== 2)
        throw Error('Invalid nested pair receipt')
      return JSON.stringify(reply.data.map(nestedReply))
    } catch {
      stopped = 'unknown'
      const failure = error(stopped, 'Nested tool receipts unavailable')
      return JSON.stringify([failure, failure])
    }
  }

  let finalize
  try {
    const context = createContext({
      __dunlinDispatch: dispatch, __dunlinDispatchPair: dispatchPair,
      __dunlinNames: JSON.stringify([...names]), __dunlinParallelReads: JSON.stringify(init.parallelReads ?? []),
      __dunlinReserveOutput: reserveOutput,
    }, { name: 'dunlin-ptc', codeGeneration: { strings: false, wasm: false } })
    finalize = bootstrap.runInContext(context, { timeout: syncTimeoutMs })
    const body = stripTypeScriptTypes(`(async () => {\n${init.code}\n})()`, { mode: 'strip' })
    const program = new Script(body, { filename: 'ptc-program.ts' })
    const returned = await program.runInContext(context, { timeout: syncTimeoutMs })
    const { value, output } = JSON.parse(finalize(stopped ? null : returned))
    return settle(value, output, stopped)
  } catch (failure) {
    const message = typeof failure?.message === 'string' ?
      failure.message.slice(0, 1024).toWellFormed().replaceAll('\0', '') : 'Program failed'
    let output = []
    try {
      const partial = finalize?.(null)
      if (partial) output = JSON.parse(partial).output
    } catch {}
    return settle(null, output, stopped ?? message)
  }
}

write({ protocol: 'dunlin.worker', major: 1, nonce, methods: [method],
  runtime: { kind: 'node-dsh-ptc.v1', node: process.versions.node } })

let used = false
for await (const line of createInterface({ input: rpcInput, crlfDelay: Infinity })) {
  let request
  try {
    request = JSON.parse(line)
    if (request?.jsonrpc !== '2.0' || !positive(request.id, Number.MAX_SAFE_INTEGER) ||
        request.method !== method || used) throw Error('PTC method unavailable')
    const names = initialize(request.params)
    used = true
    const result = await native.run({ rpcId: request.id }, () => run(request.params, names))
    write({ jsonrpc: '2.0', id: request.id, result })
  } catch {
    write({ jsonrpc: '2.0', id: request?.id ?? null,
      error: { code: -32603, message: 'PTC execution unavailable' } })
  }
}
