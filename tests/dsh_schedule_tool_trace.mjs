// Execute the fixed plugin's registered definitions with a fixture Host
// service using the fixed rule and update domains.
import assert from 'node:assert/strict'
import {readFileSync} from 'node:fs'
import {registerHooks} from 'node:module'
import {resolve} from 'node:path'
import {pathToFileURL} from 'node:url'

const root=resolve(process.argv[2])
const path=file=>pathToFileURL(resolve(root,file)).href
const domainPath=path('packages/schedule/schedule/src/domain.ts')
registerHooks({
  resolve(specifier,context,next) {
    if(specifier==='@deepseek-ai/dsh-schedule')return {url:domainPath,shortCircuit:true}
    return next(specifier,context)
  },
})
const domain=await import(domainPath)
const {resolveScheduleUpdate}=await import(path('packages/schedule/schedule/src/update.ts'))
const plugin=await import(path('packages/schedule/tool-schedule/src/index.ts'))
const now=Date.parse('2026-09-16T00:00:00Z')
Date.now=()=>now
const sessions=new Map()
let allocated=0
const owned=session=>{
  if(!sessions.has(session))sessions.set(session,new Map())
  return sessions.get(session)
}
const registered=new Map()
const host={
  tools:{register:definition=>registered.set(definition.name,definition)},
  schedule:{
    async create(session,args) {
      const selectors=[
        ['after_seconds',domain.createAfterScheduleRecord],['at',domain.createAtScheduleRecord],
        ['every_seconds',domain.createEveryScheduleRecord],['daily',domain.createDailyScheduleRecord],
        ['weekly',domain.createWeeklyScheduleRecord],['cron',domain.createCronScheduleRecord],
      ]
      const [key,create]=selectors.find(([key])=>key in args)
      const id=domain.ScheduleId('fixture-'+(++allocated))
      const row=create(id,args.prompt,args[key],now,args.title)
      owned(session).set(id,row)
      return row
    },
    async list({sessionId}) {return [...owned(sessionId).values()]},
    async catalog() {return []},
    async update({sessionId,id,expected,change,title,prompt}) {
      const result=resolveScheduleUpdate(owned(sessionId).get(id),expected,change,now,{title,prompt})
      if(result.record)owned(sessionId).set(id,result.record)
      return result
    },
    async delete({sessionId,id}) {
      if(owned(sessionId).delete(id))return {id,deleted:true}
      return {id,deleted:false,code:'schedule_not_found'}
    },
  },
}
plugin.apply({inject:(services,register)=>{assert.deepEqual(services,['schedule']);register(host)}})
assert.equal(registered.size,4)
const created={}
for(const entry of JSON.parse(readFileSync(process.argv[3],'utf8'))){
  const args={...entry.args}
  if(entry.ref)args.id=created[entry.ref].id
  const agent={options:{},session:{id:entry.child?'child':entry.other?'other':'root',
    header:{delegationDepth:entry.child?1:0}}}
  const name='schedule_'+entry.tool
  const value=await registered.get(name).execute(args,{
    agent,name,arguments:args,signal:new AbortController().signal,
    callId:'owned-call',rootCallId:'owned-call',token:Symbol('owned-call'),
  })
  if(entry.tool==='create'&&!value.code)created[entry.id]=value
  const output={id:entry.id,accepted:!value.code}
  if(Array.isArray(value))output.kinds=value.map(row=>row.kind).sort()
  else if(value.code)output.code=value.code
  else{
    for(const key of ['kind','title','prompt','state','deliveryMode','afterSeconds','everySeconds',
      'timeZone','time','weekdays','expression','deleted']){
      if(key in value)output[key]=value[key]
    }
    if(['absolute','local-at'].includes(entry.id))output.scheduledAt=value.scheduledAt
  }
  console.log(JSON.stringify(output))
}
