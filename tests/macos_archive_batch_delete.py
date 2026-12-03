#!/usr/bin/env python3
"""Actual production Swift reviewed-delete method + C SQLite on owned data.
The small host injects UI state; deletion/guards/cache cleanup are unmodified source.
No user data, model, app launch or UI automation.
"""
import ctypes as C,hashlib,json,os,sqlite3,subprocess,sys
from pathlib import Path
root=Path(__file__).resolve().parents[1]
stage=Path(sys.argv[1]).resolve();assert stage.parent==root/'build/desktop' and (stage/'OWNER').is_file()
report=Path(sys.argv[2]).resolve();work=stage/(sys.argv[3] if len(sys.argv)>3 else 'backend');work.mkdir();data=work/'data';data.mkdir(mode=0o700);project=work/'project';project.mkdir();(project/'untouched.txt').write_text('keep project')
libpath=stage/'native.dylib';lib=C.CDLL(str(libpath));P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_free',[P],None)]:
 f=getattr(lib,name);f.argtypes=args;f.restype=result
ids=['a','b','later','ordinary','active','pending','runtime']
h=lib.dc_open(str(data).encode());assert h
for ident in ids:
 assert lib.dc_add_chat(h,ident.encode(),ident.encode(),str(project).encode())
 if ident!='ordinary':
  raw=lib.dc_workspace_request(h,json.dumps(dict(op='chats.update',id=ident,field='archived',value=True)).encode());assert raw
  try:assert json.loads(C.string_at(raw))['ok']
  finally:lib.dc_free(raw)
lib.dc_close(h)
with sqlite3.connect(data/'conversations.sqlite') as db:
 db.create_function('dunlin_workspace_writer_v1',0,lambda:1)
 db.execute('update chats set state=? where id=?',(json.dumps(dict(version=1,messages=[],active=True)),'active'))
 db.execute('update chats set state=? where id=?',(json.dumps(dict(version=1,messages=[],active=False,pending='effect-unknown')),'pending'))
storepath=root/'dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceStore.swift';viewpath=root/'dunlin-copilot/macos/Sources/DunlinApp/Workspace/ArchivedChatsView.swift'
storetext=storepath.read_text();method=storetext[storetext.index('  func deleteReviewedChats('):storetext.index('  func prepareIndex()')]
view=viewpath.read_text();action=view.split('Button("永久删除 \(chats.count) 个聊天", role: .destructive) {',1)[1].split('\n        }',1)[0]
swift=work/'ActualReviewedDeletion.swift'
swift.write_text(r'''import Foundation
import CDesktop
struct Chat {let id:String}
struct Hit {let chat:String}
struct Handle {let raw:OpaquePointer}
@MainActor final class WorkspaceStore {
 var deletingChats=false,transitioning=false,creatingChat=false,attachmentInteraction=false
 var workspaceTransitioning:Bool {deletingChats || transitioning}
 var handle:Handle?;var identityEpoch:Int64=7
 let queue=DispatchQueue(label:"owned.archive.delete")
 let directory:URL
 var chats:[Chat]=[];var chatRuns:[String:Bool]=[:];var hits:[Hit]=[]
 var drafts:[String:String]=[:];var reincludeSelections:[String:String]=[:]
 var selected:String?;var draftSave:DispatchWorkItem?;var draft="saved draft"
 var messages:[String]=["visible"];var route="archive"
 init(_ directory:URL){self.directory=directory;handle=Handle(raw:dc_open(directory.path)!)}
 func reload(){};func reloadProjects(){};func reloadGrants(){}
''' + method + r'''}
@MainActor func check(_ ok:Bool,_ message:String){precondition(ok,message)}
@main struct Test {
 @MainActor static func main() async throws {
  let data=URL(fileURLWithPath:CommandLine.arguments[1]);let store=WorkspaceStore(data)
  defer{dc_close(store.handle!.raw)}
  store.chats=["a","b","ordinary","active","pending","runtime"].map{Chat(id:$0)}
  let reviewed=store.chats.filter{!["ordinary"].contains($0.id)}
  // A later archived chat was not in the immutable review snapshot.
  store.chats.append(Chat(id:"later"));store.chatRuns=["runtime":true]
  store.drafts=["a":"draftA","later":"draftLater"]
  store.hits=[Hit(chat:"a"),Hit(chat:"later")];store.reincludeSelections=["a":"x","later":"y"]
  store.selected="a"
  func confirm(ownerEpoch:Int64,chats:[Chat],keepMemories:Bool,completion:@escaping(Int)->Void){
''' + action + r'''
  }
  var staleInvoked=false
  confirm(ownerEpoch:6,chats:reviewed,keepMemories:false){_ in staleInvoked=true}
  check(!staleInvoked && !store.deletingChats,"identity mismatch must not dispatch")
  store.transitioning=true
  let blocked=await withCheckedContinuation{c in store.deleteReviewedChats(reviewed){c.resume(returning:$0)}}
  check(blocked==0,"workspace transition must block")
  store.transitioning=false
  let count=await withCheckedContinuation{c in confirm(ownerEpoch:7,chats:reviewed,keepMemories:false){c.resume(returning:$0)}}
  check(count==2,"only reviewed idle chats delete; active/pending/runtime stay")
  check(Set(store.chats.map(\.id))==Set(["ordinary","later","active","pending","runtime"]),"unselected/later rows must remain")
  check(store.drafts==["later":"draftLater"] && store.reincludeSelections==["later":"y"],"draft/selection caches scoped")
  check(store.hits.map(\.chat)==["later"],"search cache scope")
  check(store.selected==nil && store.draft.isEmpty && store.messages.isEmpty,"selected deletion clears visible chat")
  let kept=try String(contentsOf:data.deletingLastPathComponent().appendingPathComponent("project/untouched.txt"))
  check(kept=="keep project","project file unchanged")
  let second=await withCheckedContinuation{c in store.deleteReviewedChats([Chat(id:"later")],preserveMemories:true){c.resume(returning:$0)}}
  check(second==1,"explicit preserve-memories route works")
  print("PASS actual Swift ID snapshot/identity/transition/runtime guards, C active/pending refusal, partial2of5, unselected+late scope, cache cleanup, project retained, preserve flag route")
 }
}
''')
env={**os.environ,'HOME':str(stage/'home'),'TMPDIR':str(stage/'tmp')}
module=work/'modules';cmd=['swiftc','-swift-version','5','-parse-as-library','-I',str(root/'dunlin-copilot/macos/Sources/CDesktop'),'-Xcc','-I'+str(root/'include'),'-module-cache-path',str(module),str(swift),str(libpath),'-o',str(work/'check')]
runs=[]
for label,command in [('build',cmd),('run',[str(work/'check'),str(data)])]:
 with(report/('backend-'+label+'.log')).open('w')as log:p=subprocess.run(command,cwd=root,env=env,stdout=log,stderr=subprocess.STDOUT)
 runs.append(dict(label=label,command=command,exit=p.returncode))
 if p.returncode:break
with sqlite3.connect(data/'conversations.sqlite')as db:remaining=[r[0]for r in db.execute('select id from chats order by id')]
passed=all(x['exit']==0 for x in runs) and len(runs)==2 and remaining==['active','ordinary','pending','runtime']
result=dict(status='pass'if passed else'fail',inputs={str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest()for p in [storepath,viewpath]},sdk_sha256=hashlib.sha256(libpath.read_bytes()).hexdigest(),runs=runs,remaining=remaining,scope='Actual extracted Swift method/action plus canonical C SDK; injected UI host fields; synthetic SQLite active/pending fixtures only, not live model claims')
(report/'backend-result.json').write_text(json.dumps(result,indent=2)+'\n');print(result['status'],remaining);sys.exit(0 if passed else 1)
