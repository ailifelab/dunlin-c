// 使用同一份路由和请求，分别走固定原版 HTTP 监听器及桌面插件的私有桥接。
import assert from 'node:assert/strict'
import { createHash } from 'node:crypto'
import { createRequire } from 'node:module'
import { resolve } from 'node:path'
import { writeFileSync } from 'node:fs'
const build = resolve(process.argv[2])
const output = resolve(process.argv[3])
const require = createRequire(build + '/package.json')
const { Context } = await import(require.resolve('@deepseek-ai/cordis'))
const { default: WebServer } = await import(build + '/webserver.mjs')
const { installRoutes } = await import(build + '/routes.mjs')
const { installTransport } = await import(build + '/transport.mjs')
const original = new Context()
const desktop = new Context()
const owner = 'fixture'
const commands = new Map()
function owned(scope, name, value, registry) {
  const key = owner + ':' + name
  if (registry.has(key)) throw Error('duplicate contribution')
  registry.set(key, {owner, value})
  return key
}
const api = installRoutes(desktop, {owned, ownerOf:()=>owner, commands, contributions: new Map()})
const native = async (action, args) => {
  if (action === 'http') return api.request(owner, args)
  if (action === 'http.pending') return api.pending(owner, args)
  if (action === 'http.body') return api.body(owner, args)
  return api.upload(owner, action.slice('http.upload.'.length), args)
}
Object.assign(globalThis, {
  location: new URL('http://surface/'), document: new EventTarget(),
  HTMLFormElement: class {}, HTMLAnchorElement: class {}, window: globalThis
})
const cases = [
  {id:'self',path:'/api'}, {id:'child',path:'/api/list?q=1'},
  {id:'sibling',path:'/apix'}, {id:'escaped',path:'/api%2Fchild'},
  {id:'deep',path:'/api/v2/a'}, {id:'near',path:'/api/v20'},
  {id:'exact',path:'/api/v2'}, {id:'missing',path:'/unknown'},
  {id:'post',path:'/api/save',body:'{"name":"复核"}'},
  {id:'chunk',path:'/api/save',length:110000},
  {id:'cancel',path:'/api/save',body:'{}',abort:true},
  {id:'empty-post',path:'/api/save',method:'POST'},
  {id:'override',path:'/api/save',body:'{"first":1}',override:{method:'PATCH',body:'{"second":2}'}},
  {id:'chunk-large',path:'/api/catalog',length:110000,size:17*1024*1024},
  {id:'large',path:'/api/catalog',size:17*1024*1024}
]
const digest = data => createHash('sha256').update(data).digest('hex')
async function exercise(server, base, label) {
  const events = []
  const rows = []
  function register(kind, path, name) {
    return server.register({kind, path, async handler(req, res) {
      const chunks = []
      for await (const chunk of req) chunks.push(chunk)
      events.push({name, url:req.url, method:req.method, hash:digest(Buffer.concat(chunks))})
      res.setHeader('Content-Type','application/json; charset=utf-8')
      res.end(JSON.stringify({name,data:req.url==='/api/catalog'?'x'.repeat(17*1024*1024):''}))
    }})
  }
  register('prefix','/api','base')
  register('prefix','/api/v2','deep')
  let dispose
  try { dispose = register('exact','/api/v2','exact') } catch {}
  rows.push({id:'overlap',accepted:!!dispose})
  let duplicate
  try { duplicate=register('prefix','/api','duplicate') } catch {}
  rows.push({id:'duplicate',accepted:!!duplicate})
  for (const test of cases) {
    const start = events.length
    const body = test.length ? JSON.stringify({value:'x'.repeat(test.length)}) : test.body
    const signal = test.abort ? AbortSignal.abort() : undefined
    const input = new Request(base+test.path,body || test.method ? {method:test.method ?? 'POST',body,signal,headers:{'content-type':'application/json'}} : {})
    let result
    try {
      const response = await fetch(input,test.override)
      const data = await response.arrayBuffer()
      result={accepted:response.ok,status:response.status}
      if (response.ok) Object.assign(result,{bytes:data.byteLength,hash:digest(Buffer.from(data))})
    } catch (error) {
      result={accepted:false,error:error.name}
      if (!test.abort) console.error(test.id,error.message)
    }
    rows.push({id:test.id,...result,events:events.slice(start)})
  }
  if (dispose) await dispose()
  const response = await fetch(base+'/api/v2')
  rows.push({id:'after-dispose',accepted:response.ok,name:(await response.json()).name})
  writeFileSync(output+'/'+label+'.jsonl', rows.map(x=>JSON.stringify(x)).join('\n')+'\n')
  return rows
}
writeFileSync(output+'/inputs.jsonl',[{id:'overlap'},{id:'duplicate'},...cases,{id:'after-dispose'}].map(x=>JSON.stringify(x)).join('\n')+'\n')
const fiber=await original.plugin(WebServer,{host:'127.0.0.1',port:0})
try {
  const expected=await exercise(original.webServer,'http://127.0.0.1:'+original.webServer.port,'reference')
  const restore=installTransport(native)
  try {
    const actual=await exercise(desktop.webServer,'http://surface','actual')
    assert.deepEqual(actual,expected)
    console.log('PASS',actual.length)
  } finally { restore() }
} finally { await fiber.dispose() }

// 传输专属边界用桌面实际句柄验证，避免把宿主预算计作上游协议。
await assert.rejects(api.request(owner,{url:'/api/catalog'}), /response exceeds limit/)
for (const fault of ['short','oversize','mismatch']) {
  let handle
  let releases = 0
  const restore = installTransport(async (action, args) => {
    const row = await native(action,args)
    if (row.bodyHandle) {
      handle = row.bodyHandle
      assert.throws(()=>api.body('other',{id:handle,offset:0}), /unavailable/)
      if (fault==='oversize') row.gzipBytesDecoded=67108865
      if (fault==='mismatch') row.gzipBytesDecoded++
    }
    if (action==='http.body') {
      if (args.release) releases++
      else if (fault==='short') row.base64=''
    }
    return row
  })
  try {
    await assert.rejects(fetch('http://surface/api/catalog'), /Invalid|Incomplete/)
    assert.ok(handle)
    assert.equal(releases,1)
    assert.throws(()=>api.body(owner,{id:handle,offset:0}), /unavailable/)
  } finally { restore() }
}
console.log('PASS limits, ownership and release after transport failures')
