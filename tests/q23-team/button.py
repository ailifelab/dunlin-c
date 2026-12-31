"""独立编译生产发送按钮的禁用表达式，不启动应用或操作屏幕。"""
from run import out,root,digest,run
import sys,os,json
tag=sys.argv[1]
assert tag.isalnum()
src=root/'dunlin-copilot/macos/Sources/DunlinApp/Agent/AgentCollaborationView.swift'
raw=src.read_text()
assert raw.count('Button("发送协作消息")')==1
predicate=raw.split('Button("发送协作消息")')[1].split('}.disabled(',1)[1].split('\n            }',1)[0].strip()
assert predicate.endswith(')') and predicate.count('participants.contains')==2
swift="""
struct Choice {let id:String}
func disabled(_ sender:String,_ receiver:String,_ participants:[Choice],_ message:String="message",_ project:String="project",_ mailSending:Bool=false)->Bool{
    return """+predicate[:-1]+"""
}
let a=Choice(id:"sender"),b=Choice(id:"receiver")
let both=[a,b]
precondition(!disabled(a.id,b.id,both))
precondition(disabled(a.id,b.id,[a]))
precondition(disabled(a.id,b.id,[b]))
precondition(disabled(a.id,b.id,[]))
precondition(disabled(a.id,a.id,both))
precondition(disabled(a.id,b.id,both,""))
precondition(disabled(a.id,b.id,both,"text",""))
precondition(disabled(a.id,b.id,both,"text","project",true))
print("PASS production disabled expression, 8 controls including stale sender and receiver")
"""
work=out/'.work'/tag
source=work/'Button.swift'
bin=work/'button'
source.write_text(swift)
(out/'fix'/(tag+'-button.input.txt')).write_text(swift)
os.environ['Q23_TEAM_SWIFT']=str(work/'team.dylib')
cfg=json.loads((out/('swift'+tag+'.json')).read_text())
assert digest(src)==json.loads((out/('swift'+tag+'-swift.json')).read_text())[str(src.relative_to(root))]
cmd=cfg['command']
assert run('compileButton'+tag,cmd[:cmd.index('-I')]+[source,'-o',bin])
assert run('button'+tag,[bin])
