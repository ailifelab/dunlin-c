// Compare instant and fixed-rate rules with the locked DSH schedule package.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = resolve(process.argv[2]);
const url = path => pathToFileURL(resolve(root,path)).href;
const prefix = url('packages/schedule/schedule/src') + '/';
const {transformSync} = createRequire(url('fixture.mjs'))('esbuild');
registerHooks({
  load(location, context, next) {
    if (!location.startsWith(prefix) || !location.endsWith('.ts')) return next(location,context);
    const filename = fileURLToPath(location);
    const {code} = transformSync(readFileSync(filename,'utf8'),
      {loader:'ts',format:'esm',target:'es2022',sourcefile:filename});
    return {format:'module',source:code,shortCircuit:true};
  },
});

const domain = await import(prefix + 'domain.ts');
const {ScheduleRuntime} = await import(prefix + 'runtime.ts');
const asText = ms => new Date(ms).toISOString();
const title = 'Owned reminder';
const prompt = 'Owned body';

async function oneShot(kind, target, now) {
  const record = {id:'owned-reminder',kind,title,prompt,scheduledAt:asText(target)};
  if (kind==='after') record.afterSeconds=30;
  let task = {sessionId:'owned-session',record,status:'active'};
  let delivery;
  let receive;
  const committed = new Promise(resolve => { receive=resolve });
  const ctx = {
    agents:{withoutInitiator:work=>work()},
    sessionController:{resolveAgent:async id=>{
      assert.equal(id,'owned-session');
      return {agent:{session:{},followup:message=>{delivery=message}}};
    }},
    sessions:{flush:async()=>true},
    logger:{warn:message=>{throw Error(message)}},
  };
  const runtime = new ScheduleRuntime(ctx,()=>[task],work=>work(),
    async row=>{task=row;receive(row)}, {maxRecords:10,maxAgeMs:600000});
  const previous=Date.now;
  Date.now=()=>now;
  let deadline;
  try {
    runtime.requestDrive();
    const result=await Promise.race([committed,new Promise((_,reject)=>{
      deadline=setTimeout(()=>reject(Error('Owned schedule delivery did not settle')),1500);
    })]);
    assert.equal(delivery.source.kind,'schedule');
    assert.equal(result.status,'inactive');
    assert.equal(result.lastDelivery.scheduledAt,record.scheduledAt);
    return {occurrenceMs:Date.parse(result.lastDelivery.scheduledAt)};
  } finally {
    clearTimeout(deadline);
    await runtime.dispose();
    Date.now=previous;
  }
}

for (const line of readFileSync(process.argv[3],'utf8').trim().split('\n')) {
  const [id,method,kind,v,t,n]=line.trim().split(/\s+/u);
  const value=Number(v), target=Number(t), now=Number(n);
  let result;
  if (method==='first') {
    try {
      const create={
        after:domain.createAfterScheduleRecord,at:domain.createAtScheduleRecord,
        every:domain.createEveryScheduleRecord,
      }[kind];
      const record=create('owned-reminder',prompt,kind==='at'?asText(value):value,now,title);
      result={occurrenceMs:Date.parse(record.scheduledAt)};
    } catch(error) {
      assert(error instanceof domain.ScheduleInputError,error);
    }
  } else if (kind==='every') {
    try {
      const occurrence=domain.resolveEveryOccurrence({everySeconds:value,scheduledAt:asText(target)},now);
      result={occurrenceMs:Date.parse(occurrence.occurrenceAt)};
      if (occurrence.nextScheduledAt) result.nextMs=Date.parse(occurrence.nextScheduledAt);
    } catch(error) {
      assert(error instanceof domain.ScheduleLogError,error);
    }
  } else result=await oneShot(kind,target,now);
  console.log(JSON.stringify({id,accepted:result!==undefined,...result}));
}
