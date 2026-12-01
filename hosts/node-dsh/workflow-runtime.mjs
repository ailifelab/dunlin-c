import { createHash } from 'node:crypto'
import { readFile } from 'node:fs/promises'

const guest = new URL('../../compat/dsh/vendor/workflow/guest.mjs', import.meta.url)
const guestHash = '685194041adf7e55a787db84b7465b5186706dc7729bf612b1f842f9434a7138'
const bindingNames = ['begin', 'startChild', 'childResult', 'disposeChild', 'progress']

// Called inside the confined process. The owner of the bindings validates the
// request, admits child effects and joins cleanup after this function settles.
export async function runDshWorkflowGuest(bindings) {
  const host = Object.create(null)
  for (const name of bindingNames) {
    const callback = bindings?.[name]
    if (typeof callback !== 'function') throw new TypeError(`Workflow binding missing: ${name}`)
    host[name] = callback.bind(bindings)
  }

  const program = await readFile(guest)
  if (createHash('sha256').update(program).digest('hex') !== guestHash)
    throw new Error('Fixed DSH workflow guest checksum mismatch')

  const module = await import(`data:text/javascript;base64,${program.toString('base64')}`)
  return module.runWorkflowGuest(Object.freeze(host))
}
