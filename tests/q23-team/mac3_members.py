"""不改变生产刷新方法。原样复跑后另观测成员赋值和消息请求完成，保留全部业务断言。"""
import json,os,sys
from pathlib import Path
import run
m=run.out=run.out/'mac3'
w=m/'.work'
tag=sys.argv[1]
assert tag.isalnum()
lib=run.lib=run.root/'build/q23-e/libdunlin-test.dylib'
batch=json.loads((m/('primary'+tag+'.json')).read_text())
def check():
    for p,h in batch['pins'].items():assert run.digest(Path(p))==h,p
    for p,h in batch['swift'].items():assert run.digest(Path(p))==h,p
check()
src=m/('host'+tag+'.input.txt')
cfg=json.loads((m/('swift'+tag+'.json')).read_text())
assert run.digest(src)==cfg['before'][str(w/'Host.swift')]
raw=src.read_text()
def replace(one,two):
    global raw
    assert raw.count(one)==1
    raw=raw.replace(one,two)
replace(' var wrappedValue:T\n',' var changes=0\n var wrappedValue:T {didSet{changes+=1}}\n')
replace(' func choices()->[String]', ' var memberUpdates:Int {_members.changes}\n func choices()->[String]')
replace('    panel.members=[]\n    panel.refresh()\n    spin(0.2)', '''    panel.members=[]
    let prior=panel.memberUpdates
    let started=ProcessInfo.processInfo.systemUptime
    panel.refresh()
    spin(0.2)
    print("sample",panel.memberUpdates-prior,panel.choices(),panel.messageRequestID==nil)
    guard wait({panel.memberUpdates>prior && panel.messageRequestID==nil}) else{return false}
    print("completed",ProcessInfo.processInfo.systemUptime-started,panel.choices())''')
probe=w/'Members.swift'
probe.write_text(raw)
(m/('members'+tag+'.input.txt')).write_text(raw)
errors=[]
for mode,library in [('sdk',lib),('app',run.app/'Dunlin Copilot.debug.dylib')]:
    source=cfg['command'] if mode=='sdk' else json.loads((m/('debugBuild'+tag+'.json')).read_text())['command']
    original=Path(source[-1])
    stable=json.loads((m/(('' if mode=='sdk' else 'debug')+'edgefinal'+tag+'.json')).read_text())['before']
    assert run.digest(original)==stable[str(original)]
    dest=w/(mode+tag)
    dest.mkdir()
    host=dest/'team.dylib'
    os.environ.pop('Q23_TEAM_SWIFT',None)
    assert run.run(mode+'ProbeBuild'+tag,[str(probe) if p==str(w/'Host.swift') else p for p in source[:-1]]+[host])
    for label,binary in [('Original',original),('Callback',host)]:
        os.environ['Q23_TEAM_SWIFT']=str(binary)
        if not run.run(mode+label+tag,[sys.executable,'-Bu','tests/q23-team/bounds.py',run.cli,library]):
            errors.append(mode+label)
    check()
if errors:sys.exit(str(errors))
