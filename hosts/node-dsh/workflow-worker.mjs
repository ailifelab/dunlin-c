import { createReadStream, createWriteStream } from 'node:fs'
import { createInterface } from 'node:readline'
import { nativeBridge } from './native_bridge.mjs'
import { runDshWorkflowGuest } from './workflow-runtime.mjs'

const nonce = process.env.DUNLIN_WORKER_NONCE
const native = nativeBridge()
if (!native.available || !/^[a-f0-9]{64}$/.test(nonce ?? '')) throw Error('Workflow owner required')
process.chdir(process.env.HOME)
process.umask(0o077)

const method = 'workflow.run'
const limitFields = ['maxConcurrentAgents', 'maxTotalAgents', 'maxItemsPerCall', 'syncTimeoutMs']
const object = value => value !== null && typeof value === 'object' && !Array.isArray(value)
const positive = value => Number.isSafeInteger(value) && value > 0
// Explicit streams support both native sockets and guest Virtio sockets.
const rpcInput = createReadStream(null, { fd: 0, autoClose: false })
const rpcOutput = createWriteStream(null, { fd: 1, autoClose: false })
const write = value => rpcOutput.write(JSON.stringify(value) + '\n')

function initialize(init) {
  if (!object(init) || !object(init.meta) || typeof init.body !== 'string' ||
      !object(init.limits) || !limitFields.every(key => positive(init.limits[key])))
    throw Error('Invalid Workflow initialization')
  return init
}

function owner(name, args) {
  const reply = native.call(`workflow.${name}`, args)
  if (reply?.ok !== true || !Object.hasOwn(reply, 'data'))
    throw Error('Workflow binding rejected by owner')
  return reply.data
}

write({ protocol: 'dunlin.worker', major: 1, nonce, methods: [method],
  runtime: { kind: 'node-dsh-workflow.v1', node: process.versions.node } })

let used = false
for await (const line of createInterface({ input: rpcInput, crlfDelay: Infinity })) {
  let request
  try {
    request = JSON.parse(line)
    if (request?.jsonrpc !== '2.0' || !positive(request.id) || request.method !== method || used)
      throw Error('Workflow method unavailable')
    const init = initialize(request.params)
    used = true
    const result = await native.run({ rpcId: request.id }, () => runDshWorkflowGuest({
      async begin() { return init },
      async startChild(args) { return owner('startChild', args) },
      async childResult(args) { return owner('childResult', args) },
      async disposeChild(args) { return owner('disposeChild', args) },
      async progress(events) { return owner('progress', { events }) },
    }))
    write({ jsonrpc: '2.0', id: request.id, result })
  } catch {
    write({ jsonrpc: '2.0', id: request?.id ?? null,
      error: { code: -32603, message: 'Workflow execution unavailable' } })
  }
}
