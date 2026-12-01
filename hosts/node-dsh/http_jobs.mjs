import {randomUUID} from 'node:crypto';
import {ordinaryFailureCategory} from './failure_classification.mjs';
export const httpSurface=surface=>surface===''?undefined:surface;
// Private, owner-bound asynchronous responses. This scheduler never replays a
// request; C retains the original running intent until it sees a terminal receipt.
export function httpJobs(){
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
 return {
  async start(owner,args,invoke){
   // Unread receipts cannot expire: C still owns a durable running intent.
   // Both pending work and retained receipts share this bounded capacity.
   if(jobs.size>=32||[...jobs.values()].filter(r=>r.owner===owner).length>=8)throw Object.assign(Error('HTTP operation capacity exceeded'),{code:-32602});
   const id=randomUUID(),row={owner,surface:httpSurface(args._surface)};jobs.set(id,row);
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
   // Freeze the receipt before signalling abort. A retry must see the outcome
   // that was observed at cancellation, even after the handler exits.
   if(!row.receipt){
    const state=row.state??'cancelled_effects_possible';
    const failureCategory=state==='reported_failure'?ordinaryFailureCategory(row.error):undefined;
    row.receipt=failureCategory?{state,failureCategory}:{state};
    cancel(row);
   }
   return row.receipt;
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
