// 实际发布的客户端和本轮打包的工作台。目录使用内存夹具，不访问外部地址。
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {readFileSync} from 'node:fs';
import {createRequire} from 'node:module';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import vm from 'node:vm';

assert.equal(process.platform,'darwin');
const [deps,assets,packageRoot]=process.argv.slice(2);
const {JSDOM}=createRequire(resolve(deps,'package.json'))('jsdom');
const client=readFileSync(resolve(packageRoot,'client/client.js'),'utf8');
const runtime=readFileSync(resolve(assets,'web/runtime.js'),'utf8');
assert.equal(createHash('sha256').update(client).digest('hex'),'60a28fc7af356ffe67ff8a34ba1fa72dd1582e87295152f3be244b502692626f');
const verified='5582eb368c2145f21471e50d18a0f3d6da9b7c9572c19b5c98cd977bee02627e';
const plugins=Array.from({length:215},(_,i)=>({
 name:'owned-'+i,npm:'owned-'+i,category:['tools'],description:'Owned catalog item',
 url:'https://github.com/owned-list/item-'+i
}));
const lookup='/dsh-market/discovery-compatibility';
async function exercise(digest,favorite=false){
 const dom=new JSDOM('<!doctype html><html><body><div id="mount"></div></body></html>',
  {url:'https://owned.invalid/',runScripts:'outside-only',pretendToBeVisual:true});
 const w=dom.window,ctx=dom.getInternalVMContext(),errors=[],batches=[],paths=[];
 Object.assign(w,{TextEncoder,TextDecoder,Request,Response,Headers,Blob,File,FormData,structuredClone,
  ResizeObserver:class{observe(){}unobserve(){}disconnect(){}},
  IntersectionObserver:class{observe(){}unobserve(){}disconnect(){}},
  CSS:{escape:s=>s},matchMedia:()=>({matches:false,addListener(){},removeListener(){},addEventListener(){},removeEventListener(){}})});
 w.URL.createObjectURL=()=>'blob:https://owned.invalid/item';
 w.URL.revokeObjectURL=()=>{};
 w.HTMLElement.prototype.scrollIntoView=function(){};
 w.addEventListener('error',event=>errors.push(event.error));
 let release;
 const barrier=new Promise(resolve=>{release=resolve});
 const native={current:'owned',sessions:{ids:['owned'],byId:{owned:{id:'owned',title:'Owned'}},phase:'ready'},
  workspaces:{items:[],archivedSessionIds:[]}};
 const request=async(action,args)=>{
  if(action==='native.snapshot')return native;
  if(action.startsWith('native.'))return {};
  assert.equal(action,'http',action);
  paths.push(args.url);
  let body={};
  if(args.url==='/dsh-market/registry')body={registry:{plugins,updated:'2026-12-25',categories:[]},hostVersion:'0.2.1-rc.3'};
  if(args.url==='/dsh-market/status')body={pnpm:true,busy:false};
  if(args.url==='/dsh-market/installed')body={installed:{},disabled:[],live:[],favorites:favorite?[plugins[0].url]:[]};
  if(args.url==='/dsh-market/updates')body={updates:{}};
  if(args.url===lookup){
   assert.equal(args.method,'POST');
   const names=Array.from(args.body.packages);
   batches.push(names);
   await barrier;
   body={hostVersion:'0.2.1-rc.3',plugins:Object.fromEntries(names.map(name=>[name,
    {status:'unknown',basis:'undeclared',requirement:null,declarations:[]}]))};
  }
  return {status:200,headers:{'content-type':'application/json'},body};
 };
 let surface,stop;
 const wait=async test=>{
  for(let i=0;i<150;i++){
   if(test())return;
   if(errors.length)throw errors[0];
   await delay(20);
  }
  throw Error(JSON.stringify({paths,batches:batches.map(items=>items.length),page:w.document.body.textContent.slice(0,240)}));
 };
 const click=async pattern=>{
  const button=[...w.document.querySelectorAll('button')].find(el=>pattern.test(el.textContent.trim()));
  assert.ok(button,String(pattern));button.click();await delay(50);
 };
 try{
  vm.runInContext(runtime,ctx);
  stop=w.DunlinDSH.installTransport(request,digest);
  let registration;
  w.__ModuleLoader__={load:spec=>registration=spec};
  vm.runInContext(client,ctx);
  surface=await w.DunlinDSH.createSurface('owned',error=>errors.push(error),
    {slot:'dunlin.workbench',theme:'light',package:'dshmarket',config:{},native,request});
  await surface.load(registration,'dshmarket',{});
  surface.mount(w.document.getElementById('mount'));
  await wait(()=>batches.length>=2);
  await click(favorite?/^(收藏|Favorites) \(1\)$/:/^(收藏|Favorites)$/);
  if(favorite)await wait(()=>w.document.querySelector('.nUhMVa_card')?.textContent.includes('owned-0'));
  else await wait(()=>/还没有收藏|No favorites/i.test(w.document.body.textContent));
  const first=batches.length;
  release();
  await delay(300);
  console.log('FAVORITES',digest===verified?'verified':'unverified',favorite?'visible cards':'empty',first,batches.map(row=>row.length));
  if(digest===verified&&!favorite){
   assert.equal(batches.length,first,'离开目录后不应提交后续批次');
   const controller=new AbortController();
   const interrupted=w.fetch(lookup,{method:'POST',body:JSON.stringify({packages:['owned-abort']}),signal:controller.signal});
   controller.abort();
   await assert.rejects(interrupted,e=>e.name==='AbortError');
   const result=await w.fetch('/dsh-market/presets');
   assert.equal(result.status,200);
   assert.equal(batches.length,first);
  }else assert.ok(batches.length>first);
  await click(/^(发现|Discover)$/);
  await wait(()=>batches.flat().length===plugins.length);
  assert.equal(new Set(batches.flat()).size,plugins.length);
  assert.equal(w.localStorage.getItem('dshm-host-filter'),null);
  assert.deepEqual(errors,[]);
  if(digest===verified&&!favorite){
   await click(/^(收藏|Favorites)$/);
   const held=w.fetch(lookup,{method:'POST',body:JSON.stringify({packages:['owned-close']})});
   stop();stop=null;
   await assert.rejects(held,e=>e.name==='AbortError');
   assert.equal(batches.flat().length,plugins.length);
  }else if(favorite){
   w.dispatchEvent(new w.Event('pagehide'));
   await assert.rejects(w.fetch(lookup,{method:'POST',body:JSON.stringify({packages:['owned-after-close']})}),
    e=>e.name==='AbortError');
   assert.equal(batches.flat().length,plugins.length);
  }
  console.log('PASS original client',digest===verified?'verified':'unverified',batches.map(row=>row.length));
 }finally{release();await surface?.dispose();stop?.();w.close()}
}
await exercise(verified);
await exercise('0'.repeat(64));
await exercise(verified,true);
