// Load the pinned upstream inbox and its own fold. The fixture supplies only
// the projection registry, session append and notification sink.
import { readFile } from 'node:fs/promises'
import { pathToFileURL } from 'node:url'

const { ReactLoopInbox, inboxProjectionDefinition } = await import(pathToFileURL(process.argv[2]))
const cases = (await readFile(process.argv[3], 'utf8')).trim().split('\n').map(line => JSON.parse(line))

for (const fixture of cases) {
  let state = inboxProjectionDefinition.init()
  let sequence = 0
  const session = {
    id: fixture.id,
    append(type, data) {
      const event = { type, data, seq: ++sequence }
      state = inboxProjectionDefinition.apply(state, event)
      return event
    },
  }
  const registry = { stateOf: () => state }
  const inbox = new ReactLoopInbox(registry, session, { emit() {} })
  const message = (id, text) => ({ id, text })
  if (fixture.id === 'durable-inbox-targets') {
    for (const [target, text] of fixture.duringRequest) inbox.append(target, message(text, text))
    const active = inbox.claim('next-step', 1).map(item => item.text)
    inbox.append('next-step', message(fixture.nextStep, fixture.nextStep))
    const first = inbox.claim('next-turn', 2).map(item => item.text)
    const second = inbox.claim('next-turn', 3).map(item => item.text)
    process.stdout.write(JSON.stringify({ id: fixture.id, active, first, second }) + '\n')
    continue
  }
  inbox.append('next-step', message('edit', fixture.original))
  inbox.append('next-step', message('cancel', fixture.canceled))
  const replaced = inbox.replace('edit', message('edit', fixture.revision))
  const removed = inbox.remove('cancel')
  const gone = inbox.claim('next-turn', 1).map(item => item.text)
  const lateEdit = inbox.replace('edit', message('edit', 'Already consumed'))
  process.stdout.write(JSON.stringify({ id: fixture.id, accepted: replaced && removed,
    delivered: gone, lateEdit }) + '\n')
}
