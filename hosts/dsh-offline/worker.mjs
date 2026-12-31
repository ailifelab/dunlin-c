// Optional trusted host only. One serialized owner, a fresh process per role.
// Only Compact may admit effects or recover a pending operation across boots.
import {isDeepStrictEqual} from 'node:util'
import {SessionId} from '@deepseek-ai/dsh-session'
import {ToolCallId} from '@deepseek-ai/dsh-llm'
import {openProfile} from './profile.mjs'

const [expected, role] = process.argv.slice(2)
const nonce = process.env.DUNLIN_WORKER_NONCE
const digest = value => typeof value === 'string' && /^[a-f0-9]{64}$/.test(value)
const object = value => value !== null && typeof value === 'object' && !Array.isArray(value)
const limit = 1048576 // includes newline, as in dc_worker_call
const deny = code => { throw Object.assign(new Error(code), {code}) }

function execution(profile) {
  const {context, revision, applied, todo} = profile
  const session = context.sessions.create(SessionId('local'))
  const agent = {id: session.id, session}
  const rows = applied.includes('todo') ? context.tools.schemas(agent)
    .filter(s => s.name === 'todo_write').map(schema => ({...todo, schema})) : []
  if (rows.length !== Number(applied.includes('todo'))) deny('activation_failed')
  const seen = new Set()
  return {
    'tools.snapshot'() {
      if (!profile.current()) deny('revision_conflict')
      return {revision, applied, rows}
    },
    async 'tools.invoke'(p) {
      if (!profile.current()) deny('revision_conflict')
      if (!rows.length) deny('unavailable')
      if (p.revision !== revision) deny('revision_conflict')
      if (p.name !== 'todo_write' || !digest(p.operationId) || !object(p.arguments) ||
          Buffer.byteLength(JSON.stringify(p.arguments)) > 131072) deny('invalid_args')
      if (seen.has(p.operationId)) deny('duplicate_operation')
      // Bound both the replay guard and the transient projection. Never evict
      // live IDs. Rotate the owner between runs, not during a pending effect.
      if (seen.size >= 128) deny('busy')
      seen.add(p.operationId)
      const offset = session.snapshotEvents().length
      try {
        const result = await context.tools.execute({agent, signal: new AbortController().signal,
          callId: ToolCallId(p.operationId), name: p.name, arguments: p.arguments})
        const events = session.snapshotEvents().slice(offset).filter(e => e.type === 'todo/write')
        if (result.isError || events.length !== 1 ||
            !isDeepStrictEqual(events[0].data.todos, result.value.todos) ||
            !isDeepStrictEqual(events[0].data.todos, p.arguments.todos)) deny('outcome_unknown')
        return {operationId: p.operationId, writes: events.length}
      } catch {
        deny('outcome_unknown')
      }
    }
  }
}

async function send(value) {
  const data = JSON.stringify(value) + '\n'
  if (Buffer.byteLength(data) > limit) deny('oversize')
  await new Promise((resolve, reject) => process.stdout.write(data, e => e ? reject(e) : resolve()))
}

async function serve(profile) {
  const handlers = role === 'execute' ? execution(profile) : {
    'profile.inspect': profile.inspect,
    'profile.change': p => profile.change(p.action, p.key, p.revision)
  }
  handlers.shutdown = async () => { await profile.close(); return {closed: true} }
  await send({protocol: 'dunlin.worker', major: 1, nonce, methods: Object.keys(handlers)})
  let seq = 0, pending = [], bytes = 0
  for await (let chunk of process.stdin) {
    while (chunk.length) {
      const end = chunk.indexOf(10)
      bytes += end < 0 ? chunk.length : end
      if (bytes >= limit) deny('oversize')
      if (end < 0) {
        pending.push(chunk)
        break
      }
      pending.push(chunk.subarray(0, end))
      const {jsonrpc, id, method, params} = JSON.parse(Buffer.concat(pending, bytes))
      chunk = chunk.subarray(end + 1)
      pending = []
      bytes = 0
      if (jsonrpc !== '2.0' || id !== ++seq || typeof method !== 'string' ||
          !Object.hasOwn(handlers, method) || !object(params)) deny('protocol')
      const response = {jsonrpc, id}
      try {
        response.result = await handlers[method](params)
      } catch (e) {
        const safe = ['unavailable', 'unsupported', 'invalid_args', 'duplicate_operation',
                      'revision_conflict', 'busy', 'outcome_unknown', 'recovery_required', 'disk_full']
        response.error = {code: -32000, message: safe.includes(e?.code) ? e.code : 'failed'}
      }
      await send(response)
      if (method === 'shutdown') return
    }
  }
}

try {
  if (!digest(nonce)) deny('nonce')
  process.umask(0o077)
  process.chdir(process.env.HOME)
  const profile = await openProfile(process.cwd(), expected, role)
  try { await serve(profile) } finally { await profile.close() }
} catch {
  // Do not expose paths, installation diagnostics, request data or secrets.
  process.exitCode = 1
}
