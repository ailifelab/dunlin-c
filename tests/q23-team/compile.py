"""逐段原样编译生产 Swift 业务方法。仅提供独立宿主、包装状态和测试依赖。"""
from run import root,out,lib,digest,run
import sys,json
src=root/'dunlin-copilot/macos/Sources/DunlinApp'
from pathlib import Path
here=Path(__file__).parent
a=src/'Agent/AgentCollaborationView.swift'
p=src/'Agent/AgentTaskProgress.swift'
w=src/'Workspace/WorkspaceStore.swift'
import os
work=out/'.work'
if os.getenv('Q23_TEAM_SWIFT'):
    work=Path(os.environ['Q23_TEAM_SWIFT']).parent
    lib=work/'team-store.dylib'
host=work/'Host.swift'
files={}
def take(path,first=1,last=None):
    path=src/path
    files[str(path.relative_to(root))]=digest(path)
    return ''.join(path.read_text().splitlines(True)[first-1:last])+'\n'
def method(path,signature):
    raw=(src/path).read_text().splitlines()
    start,=[i for i,row in enumerate(raw) if row.startswith(signature)]
    stop=raw.index('  }',start)
    return take(path,start+1,stop+1)
body=take(a,1,137)+take(a,573,576)+take(a,668,718)+take(a,766,1012)+'}\n'
body+=take('Providers/Models.swift',223,257)+take(w,37,48)+take('Agent/GrantCancellation.swift',7,15)+take(p,3,17)
body+='extension WorkspaceStore {\n'+method(w,'  nonisolated func decode<')+method('Settings/ConfigRegistryStore.swift','  nonisolated func coreModelSettings(')+method('Agent/TrajectoryView.swift','  func readLocalView<')+method('Workspace/ProjectStore.swift','  func workspaceRequest<')+'}\n'
body+=take('Providers/NativeModelHelpers.swift')
body+=(here/'Support.swift').read_text()
body+="""
@propertyWrapper private final class Cell<T>{
 var wrappedValue:T
 init(wrappedValue:T){self.wrappedValue=wrappedValue}
}
private struct Panel {
 let store:WorkspaceStore
 @Cell var project="project"
 @Cell var sender="sender"
 @Cell var receiver="receiver"
 @Cell var message=""
 @Cell var mailTarget="next-step"
 @Cell var deliveryStatus=""
 @Cell var invitedChat=""
 @Cell var mailSending=false
 @Cell var inviting=false
 @Cell var olderMessageCursor:Int64?=nil
 @Cell var messageRequestID:UUID?=nil
 @Cell var members:[AgentMember]=[]
 @Cell var sharedMessages:[AgentSharedMessage]=[]
"""+take(a,188,241)+take(a,246,249)+'func send(){\n'+take(a,411,418)+'}\nfunc join(){\n'+take(a,487,490)+"""
 }
 func choices()->[String]{participants.map{$0.id}.sorted()}
 func refresh(){reloadMembers();reloadMessages()}
 func more(){reloadMessages(before:olderMessageCursor!)}
 func change(_ item:AgentSharedMessage,_ value:String?){controlMessage(item,replacement:value)}
}
private struct Tree {
 let store:WorkspaceStore
 let project,parent:String
 @Cell var loading=false
 @Cell var loaded=false
 @Cell var issue=""
 @Cell var rows:[AgentJob]=[]
 @Cell var before:Int64?=nil
"""+take(a,591,607)+'func fetch(){read(before:before ?? 0)}\n}\n'
for name,key,start,end,i,j in [('Progress','project',146,171,207,224),('History','chat',71,88,122,134)]:
    body+='private struct '+name+' {\nlet store:WorkspaceStore\nlet '+key+':String\n'+take(p,start,end)+"""
 @Cell var rows:[Entry]=[]
 @Cell var before:Int64?=nil
 @Cell var snapshotThrough:Int64?=nil
 @Cell var loading=false
 @Cell var failed=false
 func fetch(){load(before)}
"""+take(p,i,j)+'}\n'
body+=(here/'Exercise.swift').read_text()
host.write_text(body)
label=sys.argv[1]
(out/(label+'-swift.json')).write_text(json.dumps(files,indent=2))
cmd=['/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc','-sdk','/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk','-swift-version','5','-module-cache-path',work/'cache','-I','dunlin-copilot/macos/Sources/CDesktop','-Xcc','-Iinclude','-emit-library',host,lib,'-o',work/'team.dylib']
sys.exit(not run(label,cmd))
