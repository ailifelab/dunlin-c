// Observe fixed DSH local absolute scheduling and long-range time zone rules.
import assert from 'node:assert/strict'
import {readFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {pathToFileURL} from 'node:url'

const domain = await import(pathToFileURL(resolve(process.argv[2],
  'packages/schedule/schedule/src/domain.ts')))
for (const line of readFileSync(process.argv[3], 'utf8').trim().split('\n')) {
  if (line.startsWith('#')) continue
  const [id, operation, kind, time_zone, now, target, , ...parts] = line.split(/\s+/u)
  let result
  try {
    const title = 'Owned reminder'
    if (kind === 'local-at') {
      const [date, time] = parts
      const record = domain.createAtScheduleRecord('owned-reminder', title,
        {date, time, time_zone}, Number(now), title)
      result = {occurrenceMs:Date.parse(record.scheduledAt)}
    } else {
      assert.equal(kind,'daily')
      const record = domain.createDailyScheduleRecord('owned-reminder', title,
        {time:parts[0], time_zone}, operation === 'first' ? Number(now) : Number(target) - 86400000, title)
      if (operation === 'first') result = {occurrenceMs:Date.parse(record.scheduledAt)}
      else {
        const row = domain.resolveDailyOccurrence({
          ...record, scheduledAt:new Date(Number(target)).toISOString(),
        }, Number(now))
        result = {occurrenceMs:Date.parse(row.occurrenceAt)}
        if (row.nextScheduledAt) result.nextMs = Date.parse(row.nextScheduledAt)
      }
    }
  } catch (error) {
    assert(error instanceof domain.ScheduleInputError || error instanceof domain.ScheduleLogError, error)
  }
  console.log(JSON.stringify({id,accepted:result!==undefined,...result}))
}
