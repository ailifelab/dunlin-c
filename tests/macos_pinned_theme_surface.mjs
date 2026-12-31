// 只负责原版 React 客户端与实际 C 服务之间的桥接。状态和颜色均由插件提供。
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {createRequire} from 'node:module';
import {resolve} from 'node:path';
import {createInterface} from 'node:readline';
import {setTimeout as delay} from 'node:timers/promises';
import vm from 'node:vm';

assert.equal(process.platform,'darwin');
const [deps,runtime,mode,theme]=process.argv.slice(2);
const {JSDOM}=createRequire(resolve(deps,'package.json'))('jsdom');
const dom=new JSDOM('<!doctype html><html><body><div id="surface"></div></body></html>',
 {url:'https://owned.invalid/',runScripts:'outside-only',pretendToBeVisual:true});
const w=dom.window,ctx=dom.getInternalVMContext(),errors=[],changes=[],writes=[];
Object.assign(w,{TextEncoder,TextDecoder,Request,Response,Headers,Blob,File,FormData,structuredClone});
w.URL.createObjectURL=()=>'blob:https://owned.invalid/item';
w.URL.revokeObjectURL=()=>{};
w.addEventListener('error',event=>errors.push(event.error));
const input=createInterface({input:process.stdin});
const pending=new Map();
let seq=0,release,received=false;
const hydration=new Promise(resolve=>{release=resolve});
const send=value=>process.stdout.write(JSON.stringify(value)+'\n');
const request=async(method,args)=>{
 const id=++seq;
 const value=await new Promise(resolve=>{pending.set(id,resolve);send({id,method,args})});
 if(method==='http'&&args.url==='/catppuccin/state'){
  if(args.method==='GET'){received=true;await hydration}
  if(args.method==='PUT')writes.push(args.body.skin);
 }
 return value;
};
const wait=async test=>{
 for(let i=0;i<600;i++){
  if(errors.length)throw errors[0];
  if(test())return;
  await delay(20);
 }
 throw Error('页面未按时完成');
};
let stop;
try{
 const client=await new Promise(resolve=>input.once('line',line=>resolve(JSON.parse(line))));
 input.on('line',line=>{
  const {id,value}=JSON.parse(line);
  assert.ok(pending.has(id));
  pending.get(id)(value);pending.delete(id);
 });
 vm.runInContext(readFileSync(runtime,'utf8'),ctx);
 stop=w.DunlinDSH.installTransport(request,'');
 let registration;
 w.__ModuleLoader__={load:spec=>registration=spec};
 vm.runInContext(client.code,ctx);
 if(mode==='direct')release();
 const {presentationPublisher,config}=client;
 await w.DunlinDSH.mountNativeSurface(w.DunlinDSH,registration,
  {chat:'appearance',package:client.package,config,presentationPublisher,slot:'settings.general.item',theme},
  request,error=>errors.push(error),id=>changes.push(id));
 const button=name=>[...w.document.querySelectorAll('button')].find(b=>b.textContent.trim()===name);
 await wait(()=>received&&button('Latte'));
 // 先取得真实 GET 响应，再延后向客户端交付，覆盖原版 300ms 写回定时器。
 if(mode==='pick')button('Latte').click();
 if(mode==='clear')w.surface.setThemeDefinition(null,'light');
 await delay(430);
 const before=mode==='direct'?null:writes.slice();
 release();
 await delay(475);
 await wait(()=>pending.size===0);
 const selected=[...w.document.querySelectorAll('button[aria-pressed=true]')].map(b=>b.textContent.trim());
 send({result:{before,writes,changes,selected,skin:w.localStorage.getItem('dsh-catppuccin:skin')}});
 assert.deepEqual(errors,[]);
}finally{
 release();stop?.();await w.surface?.dispose();input.close();dom.window.close();
}
