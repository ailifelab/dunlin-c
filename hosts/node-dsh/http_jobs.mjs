import {randomUUID} from 'node:crypto';
import {ordinaryFailureCategory} from './failure_classification.mjs';
export const httpSurface=surface=>surface===''?undefined:surface;
// Private, owner-bound asynchronous responses. This scheduler never replays a
// request; C retains the original running intent until it sees a terminal receipt.
export function httpJobs(drainLookup){
 const jobs=new Map();
 const unavailable=()=>Object.assign(Error('HTTP operation unavailable'),{code:-32602});
 const owned=(owner,args)=>{
  const row=jobs.get(args.id);
  if(!row||row.owner!==owner||row.surface!==httpSurface(args._surface)||row.released)throw unavailable();
  return row;
 };
 const cancel=row=>{
  if(row.state||row.cancelled)return;
  row.cancelled=true;
  row.abort();
 };
 // 只允许 C 宿主核定的目录查询先取得原回执。时间预算与原版一次元数据读取
 // 相同，低于 15 秒 RPC 上限，所有并发批次共用，不随请求数量叠加。
 const drain=async(row,active)=>{
  const now=performance.now(),deadline=now+8000;
  for(const other of active)if(other.surface===row.surface)other.deadline??=deadline;
  const remaining=row.deadline-now;
  if(remaining<=0)return;
  let timer;
  try{await Promise.race([row.stopped,new Promise(resolve=>{timer=setTimeout(resolve,remaining)})])}
  finally{clearTimeout(timer)}
 };
 const snapshot=row=>{
  // 先冻结已观察的结果，再通知取消。稍后退出的处理器不能改写原始回执。
  if(!row.receipt){
   const state=row.state??'cancelled_effects_possible';
   const failureCategory=state==='reported_failure'?ordinaryFailureCategory(row.error):undefined;
   row.receipt=failureCategory?{state,failureCategory}:{state};
   cancel(row);
  }
  return row.receipt;
 };
 return {
  async start(owner,args,invoke){
   // Unread receipts cannot expire: C still owns a durable running intent.
   // Both pending work and retained receipts share this bounded capacity.
   if(jobs.size>=32||[...jobs.values()].filter(r=>r.owner===owner).length>=8)throw Object.assign(Error('HTTP operation capacity exceeded'),{code:-32602});
   const id=randomUUID(),row={owner,surface:httpSurface(args._surface),lookup:drainLookup?.(owner,args)===true};jobs.set(id,row);
   let operation;try{operation=invoke()}catch(error){jobs.delete(id);throw error}row.abort=()=>operation?.abort?.();
   const settled=Promise.resolve(operation).then(
    response=>{row.response=response;row.state='reported'},
    error=>{row.error=error;row.state='reported_failure'}
   );
   row.stopped=Promise.all([settled,operation?.handlerSettled]);
   let timer;await Promise.race([settled,new Promise(resolve=>{timer=setTimeout(resolve,100)})]);clearTimeout(timer);
   if(!row.state)return {pendingHandle:id};
   jobs.delete(id);
   if(row.state==='reported_failure')throw row.error;
   return row.response;
  },
  read(owner,args){
   const row=owned(owner,args);
   if(args.release){
    cancel(row);
    if(row.cancelled){
     row.released=true;
     void row.stopped.then(()=>jobs.delete(args.id));
    }else jobs.delete(args.id);
    return {ready:true,cancelled:!!row.cancelled};
   }
   if(!row.state||row.cancelled)return {ready:false};
   if(row.state==='reported_failure')throw row.error;
   return {ready:true,response:row.response};
  },
  observe(owner,args){
   const row=owned(owner,args);
   if(row.lookup&&!row.state&&!row.cancelled&&!row.receipt){
    // 同一轮可能先观察到写操作。已发取消但处理器未退场时仍走原处置流程。
    const active=[...jobs.values()].filter(other=>other.owner===owner&&(!other.state||other.cancelled));
    if(active.every(other=>other.lookup&&!other.cancelled))return drain(row,active).then(()=>{
     if(owned(owner,args)!==row)throw unavailable();
     return snapshot(row);
    });
   }
   return snapshot(row);
  },
  async close(owner,surface,all=false){
   const selected=[...jobs].filter(([,row])=>row.owner===owner&&(all||row.surface===httpSurface(surface)));
   for(const [,row]of selected)cancel(row);
   const stopped=Promise.all(selected.filter(([,row])=>row.cancelled).map(([,row])=>row.stopped));
   let timer;await Promise.race([stopped,new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error('HTTP operation did not stop on disposal')),2000)})]).finally(()=>clearTimeout(timer));
   for(const [id]of selected)jobs.delete(id);
  }
 };
}
