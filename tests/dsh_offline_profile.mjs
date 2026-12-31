// Isolated consumer. Each invocation is a fresh process inside the staged host.
import assert from 'node:assert/strict'
import {realpathSync} from 'node:fs'
import {SessionId} from '@deepseek-ai/dsh-session'
import {ToolCallId} from '@deepseek-ai/dsh-llm'
import {openProfile} from './profile.mjs'

process.umask(0o077)
const [mode, action, expected] = process.argv.slice(2)
const root = realpathSync(process.env.HOME)
const log = data => process.stdout.write(JSON.stringify({mode, action, ...data}) + '\n')
const active = ['disable', 'interrupt', 'active'].includes(action)
const profile = await openProfile(root, expected, mode)
const ctx = profile.context

async function probe(active, timeout) {
  const session = ctx.sessions.create(SessionId('local'))
  const agent = {id: session.id, session}
  const run = (name, args, signal = new AbortController().signal) =>
    ctx.tools.execute({agent, signal, arguments: args, callId: ToolCallId(name), name})
  assert.equal(!!ctx.tools.get('todo_write', agent), active)
  const todos = [{content: '回读', status: 'pending'}]
  const result = await run('todo_write', {todos})
  assert.equal(result.isError, !active)
  const events = session.snapshotEvents().filter(e => e.type === 'todo/write')
  assert.equal(events.length, Number(active))
  if (active) {
    assert.deepEqual(result.value.todos, todos)
    assert.deepEqual(events[0].data.todos, todos)
  }
  let interrupted = false
  const dispose = ctx.tools.register({
    name: 'deadline_probe', description: 'bounded local timer', parameters: {}, timeoutMs: 25,
    output: {schema: {type: 'string'}, render: (_, text) => [{type: 'text', text}]},
    execute: (_, exec) => new Promise(resolve => {
      const timer = setTimeout(() => resolve('finished'), 125)
      exec.signal.addEventListener('abort', () => {
        clearTimeout(timer)
        interrupted = true
        resolve('interrupted')
      }, {once: true})
    })
  })
  const timed = await run('deadline_probe', {})
  assert.equal(interrupted, timeout)
  assert.equal(timed.isError, timeout)
  if (timeout) assert.equal(timed.error.info.code, 'TOOL_TIMEOUT')
  else assert.equal(timed.value, 'finished')
  dispose()
  log({todoWrites: events.length, interrupted, timeout: timed.error?.info?.code ?? null})
}

async function inspect(installed, desired) {
  const snapshot = await profile.inspect()
  assert.equal(snapshot.packages.length, 2)
  for (const p of snapshot.packages) {
    assert.equal(p.installed, installed)
    assert.equal(p.desired, desired)
    assert.equal(p.version, installed ? '0.2.1-rc.3' : null)
    assert.equal(p.failure, null)
  }
  log({packages: snapshot.packages})
  return snapshot.revision
}
try {
  if (mode === 'execute') {
    const timeout = active || action === 'timeout-only'
    assert.deepEqual(profile.applied.sort(), timeout ? (active ? ['timeout-policy', 'todo'] : ['timeout-policy']) : [])
    assert.equal(profile.change, undefined)
    assert.equal(ctx.get('pluginManager'), undefined)
    assert.equal(ctx.get('configEditor'), undefined)
    assert.equal(ctx.tools.get('plugin_manager'), undefined)
    await probe(active, timeout)
  } else {
    assert.equal(ctx, undefined)
    let revision = await inspect(!['install', 'removed'].includes(action), active)
    await assert.rejects(profile.change('install', 'other', revision), {code: 'unsupported'})
    await assert.rejects(profile.change('install', 'todo', revision, AbortSignal.abort()), {code: 'cancelled'})
    if (!['active', 'removed'].includes(action)) {
      for (const key of ['todo', 'timeout-policy']) {
        const previous = revision
        const abort = new AbortController()
        const result = await profile.change(action === 'interrupt' ? 'install' : action,
          key, revision, abort.signal, phase => {
            if (action === 'interrupt' && phase === 'installing') abort.abort()
          })
        const {revision: next, ...data} = result
        log(data)
        assert.equal(result.failure, null)
        if (action === 'interrupt') {
          assert.equal(abort.signal.aborted, true)
          assert.equal(result.application, 'cancelled')
          assert.equal(result.changed, false)
          assert.equal(next, previous)
        } else {
          assert.equal(result.changed, true)
          assert.equal(result.restartRequired, true)
          assert.notEqual(next, previous)
          if (['install', 'remove'].includes(action)) assert.equal(result.pnpm, 0)
          await assert.rejects(profile.change('disable', key, previous), {code: 'revision_conflict'})
        }
        revision = next
      }
      assert.equal(await inspect(action !== 'remove', !['disable', 'remove'].includes(action)), revision)
    }
  }
} finally {
  await profile.close()
}
if (mode !== 'execute') await assert.rejects(profile.inspect(), {code: 'unavailable'})
