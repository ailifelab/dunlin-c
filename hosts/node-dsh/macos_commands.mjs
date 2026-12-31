// 仅兼容 C 安装器固定的原版完整包（含 +dunlin.3 清单）。变更后先复核路由契约。
// 所有入口都是手工选择的无参命令，不发布成模型工具，也不允许传入任意 URL。
import {setTimeout as delay} from 'node:timers/promises';

const marketDigest='5582eb368c2145f21471e50d18a0f3d6da9b7c9572c19b5c98cd977bee02627e';
const selections=new Map([
 ['4b542056e629a4d7e1856031c9ed54d1cfa4709ce95288916fe905c532e04d58',
  ['sidebar_files','查看当前聊天的项目文件','/sidebar/api/fs.tree',sidebar]],
 ['a4c91c81784cc94a4a8b7acca948b14bdde6c0e6a8c853d5b468c395893a3e76',
  ['catppuccin_themes','查看 Catppuccin 主题与已保存的选择','/catppuccin/state',themes]],
 [marketDigest,
  ['market_presets','列出插件市场的本地预设','/dsh-market/presets',presets]],
 ['b00e96b23b1dabd3cb1a8c653677385d5fb8c08f5caf54608613c8400c528a51',
  ['project_cards','查看项目看板的活跃卡片','/_dsh/dsh-project-manager/state',cards]]
]);

// 原版用 POST 批量查兼容元数据，最多 64 项。只为此固定契约等候已有读取，
// 不从调用端接收路由权限，也不处理安装、更新、取消或其他插件的请求。
export function isMarketLookup(plugin,args){
 if(plugin?.name!=='dshmarket'||plugin.digest!==marketDigest||
    args.method!=='POST'||args.url!=='/dsh-market/discovery-compatibility'||
    typeof args._surface!=='string'||!args._surface||args.bodyBase64!==undefined||args.bodyBuffer!==undefined)
  return false;
 const body=args.body;
 if(!Array.isArray(body?.packages)||Object.keys(body).some(key=>!['packages','entries'].includes(key)))return false;
 const entries=body.entries===undefined?[]:body.entries;
 return Array.isArray(entries)&&body.packages.length+entries.length<=64&&
  [...body.packages,...entries].every(item=>typeof item==='string');
}

// 慢路由沿用宿主的单次请求和所有权检查，只轮询原回执，不能重发。
async function readRoute({routes,owner},url,body){
 let response=await routes.request(owner,{url,method:body?'POST':'GET',body,_timeoutMs:5000});
 const id=response.pendingHandle;
 if(id){
  try{
   for(;;){
    const receipt=routes.pending(owner,{id});
    if(receipt.ready){response=receipt.response;break}
    await delay(20);
   }
  }finally{routes.pending(owner,{id,release:true})}
 }
 const handle=response.bodyHandle;
 try{
  if(response.status!==200)throw Error('Plugin route failed');
  if(!handle)return response.body;
  if(response.bytes>4194304)throw Error('Plugin state exceeds projection limit');
  const blocks=[];
  for(let offset=0;offset<response.bytes;){
   const block=Buffer.from(routes.body(owner,{id:handle,offset}).base64,'base64');
   if(!block.length)throw Error('Empty plugin response block');
   blocks.push(block);offset+=block.length;
  }
  return JSON.parse(Buffer.concat(blocks).toString('utf8'));
 }finally{if(handle)routes.body(owner,{id:handle,release:true})}
}

async function sidebar(host,url){
 // 由 C 重新核对当前聊天的目录、设备号和 inode，入参不能指定其他会话或路径。
 const context=host.root.get('dunlinNativeContext');
 const spaces=context.workspaces(),work=spaces?.[0];
 if(spaces?.length!==1||work.sessionIds.length!==1)return {ok:false,error:'workspace_required'};
 const result=await readRoute(host,url,{sessionId:work.sessionIds[0],path:work.path});
 const tree=result?.value;
 if(!result?.ok||tree?.path!==work.path||context.workspace()!==work.path||!Array.isArray(tree.entries))
  return {ok:false,error:'workspace_unavailable'};
 const visible=tree.entries.filter(file=>!file.hidden&&!file.name.startsWith('.'));
 const entries=visible.slice(0,100).map(({name,isDir,isSymlink})=>({name,isDir,isSymlink}));
 return {entries,truncated:!!tree.truncated||entries.length<visible.length};
}

async function themes(host,url){
 const state=await readRoute(host,url);
 const themes=[];
 for(const {owner,value} of host.contributions.values()){
  if(owner!==host.owner||value.kind!=='theme')continue;
  const {name,title,scheme}=value;
  themes.push({name,title,scheme});
 }
 return {themes,selected:themes.some(item=>item.name===state.skin)?state.skin:null};
}

async function presets(host,url){
 const {presets}=await readRoute(host,url);
 const rows=presets.slice(0,50).map(item=>({
  name:item.name,bundles:item.bundleOrder.length,disabled:item.disabled.length
 }));
 return {presets:rows,truncated:rows.length<presets.length};
}

async function cards(host,url){
 const {ok,board}=await readRoute(host,url);
 if(!ok||!Array.isArray(board?.cards)||!Array.isArray(board.groups))throw Error('Invalid board');
 const groups=new Map(board.groups.map(group=>[group.id,group]));
 const cards=[];
 let truncated=false;
 const label=text=>{
  if(text.length<=120)return text;
  truncated=true;
  return Array.from(text).slice(0,120).join('')+'…';
 };
 for(const card of board.cards){
  const group=groups.get(card.g);
  if(!group||card.archivedAt||group.archivedAt)continue;
  if(cards.length===32){truncated=true;break}
  const status=group.statuses.find(row=>row.id===card.col);
  cards.push({title:label(card.t),group:label(group.name),status:label(status?.name??card.col)});
 }
 return {cards,truncated};
}

export function register(scope,host){
 const item=selections.get(host.digest);
 if(!item)return;
 const [command,title,route,project]=item;
 const registry=host.root.get('dunlin');
 registry.registerCommand(scope,command,async args=>{
  if(Array.isArray(args)||typeof args!=='object'||Object.keys(args).length)
   return {ok:false,error:'unexpected_arguments'};
  try{return {ok:true,route,...await project(host,route)}}
  catch{return {ok:false,route,error:'plugin_state_unavailable'}}
 });
 registry.contribute(scope,command,{kind:'command',title,command});
}
