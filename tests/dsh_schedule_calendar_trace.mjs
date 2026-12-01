// Observe the fixed DSH calendar rules, without substituting an expected calendar.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { createRequire, registerHooks } from 'node:module'
import { resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

const root = resolve(process.argv[2])
const prefix = pathToFileURL(resolve(root, 'packages/schedule/schedule/src')).href + '/'
const {transformSync} = createRequire(pathToFileURL(resolve(root, 'fixture.mjs')))('esbuild')
registerHooks({
  load(url, context, next) {
    if (!url.startsWith(prefix) || !url.endsWith('.ts')) return next(url, context)
    const filename = fileURLToPath(url)
    const {code} = transformSync(readFileSync(filename, 'utf8'), {
      loader:'ts', format:'esm', target:'es2022', sourcefile:filename,
    })
    return {format:'module', source:code, shortCircuit:true}
  },
})

const domain = await import(prefix + 'domain.ts')
const create = {
  daily: domain.createDailyScheduleRecord,
  weekly: domain.createWeeklyScheduleRecord,
  cron: domain.createCronScheduleRecord,
}
for (const line of readFileSync(process.argv[3], 'utf8').trim().split('\n')) {
  if (line.startsWith('#')) continue
  const [id, operation, kind, time_zone, now, target, weekdays, ...rule] = line.split(/\s+/u)
  const expression = rule.join(' ')
  const selector = kind === 'cron' ? {expression, time_zone} : {time:expression, time_zone}
  if (kind === 'weekly') selector.weekdays = [1,2,3,4,5,6,7].filter(day =>
    (Number(weekdays) & (1 << (day - 1))) !== 0)
  let result
  try {
    const record = create[kind]('owned-reminder', 'Owned reminder body', selector,
      operation === 'first' ? Number(now) : Number(target) - 86400000, 'Owned reminder')
    if (operation === 'first') {
      result = {occurrenceMs:Date.parse(record.scheduledAt)}
    } else {
      const outcome = domain.resolveRecurringOccurrence({
        ...record, scheduledAt:new Date(Number(target)).toISOString(),
      }, Number(now))
      result = {occurrenceMs:Date.parse(outcome.occurrenceAt)}
      if (outcome.nextScheduledAt) result.nextMs = Date.parse(outcome.nextScheduledAt)
    }
  } catch (error) {
    assert(error instanceof domain.ScheduleInputError || error instanceof domain.ScheduleLogError, error)
  }
  console.log(JSON.stringify({id, accepted:result !== undefined, ...result}))
}
