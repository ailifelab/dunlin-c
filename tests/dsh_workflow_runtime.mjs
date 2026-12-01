import assert from 'node:assert/strict'
import { appendFile, cp, mkdir, mkdtemp, rm } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { pathToFileURL } from 'node:url'

const assets = process.argv[2] ?? '.'
const entry = 'hosts/node-dsh/workflow-runtime.mjs'
const vendor = 'compat/dsh/vendor/workflow'
const { runDshWorkflowGuest } = await import(pathToFileURL(join(assets, entry)))
const limits = { maxConcurrentAgents: 2, maxTotalAgents: 5, maxItemsPerCall: 5, syncTimeoutMs: 100 }
const meta = {
  name: 'owned-workflow',
  description: 'Run independent fixture tasks',
  phases: [{ title: 'Collect', provider: 'phase-provider', model: 'phase-model' }],
}

function fixture(body, { startResult, args = {}, configuredLimits = limits, progressError } = {}) {
  const calls = []
  const events = []
  const results = new Map()
  const disposed = []
  const bindings = {
    async begin(input) {
      assert.deepEqual(input, {})
      return { meta, body, args, limits: configuredLimits }
    },
    async startChild(request) {
      calls.push(request)
      const callId = calls.length
      results.set(callId, startResult ? startResult(request) : Promise.resolve({
        stopReason: 'completed', output: [{ type: 'text', text: request.prompt }],
      }))
      return { callId, childId: `fixture-${callId}` }
    },
    async childResult({ callId }) {
      assert.ok(results.has(callId))
      return results.get(callId)
    },
    async disposeChild({ callId }) {
      assert.ok(results.delete(callId))
      disposed.push(callId)
      return null
    },
    async progress(batch) {
      events.push(...batch)
      if (progressError) throw Error(progressError)
      return null
    },
  }
  return { run: () => runDshWorkflowGuest(bindings), calls, events, results, disposed, bindings }
}

async function waitFor(condition) {
  const end = Date.now() + 2000
  while (!condition()) {
    assert.ok(Date.now() < end, 'expected guest binding was never called')
    await new Promise(resolve => setTimeout(resolve, 5))
  }
}

const first = Promise.withResolvers()
const second = Promise.withResolvers()
const fanout = fixture(`
  phase('Collect')
  log('owned marker')
  return await parallel([() => agent(args.first), () => agent(args.second, { label: 'Second' })])
`, { args: { first: 'first prompt', second: 'second prompt' },
  startResult: request => request.prompt === 'first prompt' ? first.promise : second.promise })
const pending = fanout.run()
await waitFor(() => fanout.calls.length === 2)
assert.ok(fanout.calls.every(call => !Object.hasOwn(call, 'provider') && !Object.hasOwn(call, 'model')))
second.resolve({ stopReason: 'failed', output: [] })
await waitFor(() => fanout.disposed.includes(2))
first.resolve({ stopReason: 'completed', output: [{ type: 'text', text: 'first reply' }] })
const result = await pending
assert.deepEqual(result.value, ['first reply', null])
assert.equal(result.stopReason, 'completed')
assert.equal(result.agentsStarted, 2)
assert.deepEqual(fanout.disposed, [2, 1])
assert.deepEqual(fanout.events.map(event => event.type),
  ['phase', 'log', 'agent-start', 'agent-start', 'agent-end', 'agent-end'])
assert.deepEqual(fanout.events.filter(event => event.type === 'agent-start').map(event => event.info.phase),
  ['Collect', 'Collect'])
assert.deepEqual(fanout.events.filter(event => event.type === 'agent-end').map(event => event.info.outcome),
  ['failed', 'completed'])
assert.equal(fanout.results.size, 0)

const pipeline = fixture(`
  return await pipeline(['good', 'bad'], (previous, item) => {
    if (item === 'bad') throw Error('owned item failure')
    return item
  }, previous => agent(previous, {
    provider: 'chosen-provider',
    model: 'chosen-model',
    schema: { type: 'object', properties: { answer: { type: 'integer' } }, required: ['answer'] },
  }))
`, { startResult: () => ({ stopReason: 'completed', output: [], structured: { answer: 42 } }) })
assert.deepEqual((await pipeline.run()).value, [{ answer: 42 }, null])
assert.deepEqual(pipeline.calls.map(({ prompt, provider, model }) => [prompt, provider, model]),
  [['good', 'chosen-provider', 'chosen-model']])
assert.deepEqual(pipeline.disposed, [1])

for (const [script, expected] of [
  ["return await agent('x', { unknown: true })", /unknown|option/i],
  ["return await agent('x', { schema: { type: 'object', minProperties: 1 } })", /schema|minProperties/i],
  ['const cyclic = {}; cyclic.self = cyclic; return cyclic', /circular/i],
  ['return await parallel(new Array(6).fill(() => null))', /per-call cap/i],
  ['while (true) {}', /timed out/i],
]) {
  const bad = fixture(script)
  const failure = await bad.run()
  assert.equal(failure.stopReason, 'error', failure.error)
  assert.match(failure.error, expected)
  assert.equal(bad.calls.length, 0)
}
const capped = fixture("await agent('first'); return await agent('second')",
  { configuredLimits: { ...limits, maxConcurrentAgents: 1, maxTotalAgents: 1 } })
assert.equal((await capped.run()).stopReason, 'error')
assert.deepEqual(capped.calls.map(call => call.prompt), ['first'])
assert.deepEqual(capped.disposed, [1])

const rejectedProgress = fixture("log('owned'); return 1", { progressError: 'progress rejected' })
assert.match((await rejectedProgress.run()).error, /progress rejected/)
await assert.rejects(runDshWorkflowGuest({}), /Workflow binding missing: begin/)

const tampered = await mkdtemp(join(tmpdir(), 'dunlin-workflow-'))
try {
  await mkdir(join(tampered, 'hosts/node-dsh'), { recursive: true })
  await mkdir(join(tampered, 'compat/dsh/vendor'), { recursive: true })
  await cp(join(assets, entry), join(tampered, entry))
  await cp(join(assets, vendor), join(tampered, vendor), { recursive: true })
  await appendFile(join(tampered, vendor, 'guest.mjs'), '\n// fixture mismatch\n')
  const loader = await import(pathToFileURL(join(tampered, entry)))
  let began = false
  await assert.rejects(loader.runDshWorkflowGuest({
    ...fanout.bindings, begin: async () => { began = true },
  }), /Fixed DSH workflow guest checksum mismatch/)
  assert.equal(began, false)
} finally {
  await rm(tampered, { recursive: true, force: true })
}

console.log('PASS fixed DSH guest fan-out, pipeline, structured output, partial failure, progress, limits, cleanup and hash refusal')
