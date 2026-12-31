// 调度器边界单测。实际原版服务和客户端分别由同目录两份集成测试核对。
import assert from 'node:assert/strict';
import {setTimeout as delay} from 'node:timers/promises';
import {httpJobs} from '../hosts/node-dsh/http_jobs.mjs';
import {isMarketLookup} from '../hosts/node-dsh/macos_commands.mjs';

assert.equal(process.platform,'darwin');
const plugin={name:'dshmarket',digest:'5582eb368c2145f21471e50d18a0f3d6da9b7c9572c19b5c98cd977bee02627e'};
const lookup={_surface:'original',method:'POST',url:'/dsh-market/discovery-compatibility',body:{packages:['first']}};
const approved=(owner,args)=>isMarketLookup(owner==='original'?plugin:null,args);
for(const args of [{_surface:''},{method:'GET'},{url:'/dsh-market/install'},{url:lookup.url+'?force=1'},
 {body:{packages:['first'],install:true}},{body:{packages:Array(65).fill('other')}},
 {body:{packages:[],entries:[true]}},{bodyBuffer:Buffer.from('')},{bodyBase64:'e30='}]){
 assert.ok(!isMarketLookup(plugin,{...lookup,...args}));
}
assert.ok(isMarketLookup(plugin,lookup));
assert.ok(!isMarketLookup({...plugin,digest:'0'.repeat(64)},lookup));
assert.ok(!isMarketLookup({...plugin,name:'other'},lookup));
console.log('PASS digest, owner, method, surface, fixed path and bounded argument contract');

async function start(jobs,args=lookup,hang=false){
 const response=Promise.withResolvers(),handler=Promise.withResolvers();
 let cancelled=0;
 const operation=Object.assign(response.promise,{
  handlerSettled:handler.promise,
  abort(){
   cancelled++;
   response.reject(new DOMException('aborted','AbortError'));
   if(!hang)handler.resolve();
  }
 });
 const {pendingHandle:id}=await jobs.start('original',args,()=>operation);
 assert.ok(id);
 return {
  id,handle:{id,_surface:args._surface},cancelled:()=>cancelled,
  succeed(){response.resolve({status:200});handler.resolve()},
  fail(){response.reject(Object.assign(Error('timed out'),{code:'ETIMEDOUT'}));handler.resolve()},
  finish(){handler.resolve()}
 };
}
{
 const jobs=httpJobs(approved);
 const good=await start(jobs),failed=await start(jobs);
 assert.throws(()=>jobs.observe('other',good.handle),/unavailable/);
 assert.throws(()=>jobs.observe('original',{...good.handle,_surface:'other'}),/unavailable/);
 const first=jobs.observe('original',good.handle),second=jobs.observe('original',failed.handle);
 assert.ok(first instanceof Promise&&second instanceof Promise);
 good.succeed();failed.fail();
 assert.deepEqual(await first,{state:'reported'});
 assert.deepEqual(await second,{state:'reported_failure',failureCategory:'network_timeout'});
 assert.equal(good.cancelled()+failed.cancelled(),0);
 await jobs.close('original','original');
 assert.throws(()=>jobs.read('original',good.handle),/unavailable/);
 console.log('PASS exact terminal success and network failure, owner and surface checks, post-close refusal');
}
for(const order of ['metadata-first','mutation-first']){
 const jobs=httpJobs(approved),read=await start(jobs);
 const mutate=await start(jobs,{...lookup,url:'/dsh-market/install'},true);
 for(const op of (order==='metadata-first'?[read,mutate]:[mutate,read])){
  const receipt=jobs.observe('original',op.handle);
  assert.deepEqual(receipt,{state:'cancelled_effects_possible'},order);
  assert.equal(op.cancelled(),1);
 }
 mutate.finish();
 await jobs.close('original','original');
 console.log('PASS mixed requests cancel immediately',order);
}
{
 const jobs=httpJobs(approved),row=await start(jobs,lookup,true);
 const result=jobs.read('original',{...row.handle,release:true});
 assert.equal(result.cancelled,true);
 const startAt=performance.now();
 await assert.rejects(jobs.close('original','original'),/did not stop/);
 const elapsed=performance.now()-startAt;
 assert.ok(elapsed>=1900&&elapsed<3500,elapsed);
 row.finish();
 await jobs.close('original','original');
 console.log('PASS explicit cancellation and original handler shutdown deadline',Math.round(elapsed),'ms');
}
{
 const jobs=httpJobs(approved);
 const [a,b]=await Promise.all([start(jobs),start(jobs)]);
 const startAt=performance.now();
 const first=await jobs.observe('original',a.handle);
 const second=await jobs.observe('original',b.handle);
 const elapsed=performance.now()-startAt;
 assert.ok(elapsed>=7900&&elapsed<10500,elapsed);
 assert.equal(first.state,'cancelled_effects_possible');
 assert.equal(second.state,'cancelled_effects_possible');
 await delay(10);
 assert.deepEqual(await jobs.observe('original',a.handle),first);
 assert.deepEqual(await jobs.observe('original',b.handle),second);
 assert.equal(a.cancelled()+b.cancelled(),2);
 await jobs.close('original','original');
 console.log('PASS bounded shared deadline, unresolved read remains uncertain',Math.round(elapsed),'ms');
}
