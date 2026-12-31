"""交替打开同一私有身份。每一阶段关闭写者后再切换客户端。"""
import os,sys,subprocess,tempfile,json,hashlib
from pathlib import Path
from run import cli,sdk,out,repo,sha
assert sys.platform=='darwin' and __debug__
os.umask(0o077)
work=out/'.work'
host=work/'Host'
fixture=work/'dunlin-search-fixture'
for f in [host,fixture,cli,sdk,Path(__file__)]:
    print(sha(f),f)
sys.path.insert(0,str(repo/'tests'))
sys.argv=[__file__,str(cli),str(sdk)]
from cli_desktop_controls import invoke
from cli_desktop_workspace_plus import workspace_ready,ws_apply,ws_invoke,read
import cli_desktop_remote_settings as remote
import cli_desktop_prefs as prefs
sys.argv=[__file__,str(fixture),str(sdk),'fixture']
import cli_desktop_search as web

def run(base):
    for name in ('HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','TMPDIR','XDG_CACHE_HOME'):
        os.environ[name]=str(base)
    slots=base/'slots'
    slots.mkdir()
    root=workspace_ready(base)
    os.environ['Q23_SLOTS']=str(slots)
    for name in ['cmd','lab','independent']:
        (base/name).mkdir()
    doc=base/'lab/note.txt'
    doc.write_text('version one')
    def gui(phase):
        print('Swift',phase,flush=True)
        subprocess.run([str(host),str(root),phase],cwd=base,timeout=35,check=True)
    def cmd(*args):
        value=(invoke(root,"--identity","local","--json",*args) if args==("web-search-show",) else ws_invoke(root,*args))
        print('Xcode',*args,json.dumps(value,ensure_ascii=False))
        return value
    def project():
        return cmd('project-show','lab')['project']
    def workspace():
        return cmd('session-workspace','first')['workspace']
    def apply(*args):
        print('Xcode preview + confirm',*args,ws_apply(root,*args))
    assert cmd('project-search','policy','readOnly')['projects'][0]['id']=='proj'
    cmd('project-add','cmd','命令项目',str(base/'cmd'))
    prefs.review(root,prefs.show(root),'theme','dark','send-key','command-return','summary-output','384')
    gui('write')
    p=project()
    assert p['name']=='图形改名' and not p['expanded'] and p['policy']=='noTools' and p['model']=='m2'
    assert p['revision']==4 and p['instructionBytes']==len('合成项目说明'.encode())
    assert cmd('project-search','图形','policy','noTools')['projects'][0]['id']=='lab'
    ref=cmd('project-references','lab')['references'][0]
    assert ref['baselineSHA']==ref['currentSHA']==sha(doc)
    assert workspace()['project']=='proj' and read(root,'chats.workspace.get',chat='first')['path']==str(base/'independent')
    apply('session-project','first')
    cmd('--revision','4','project-rename','lab','CLI改名')
    cmd('--revision','5','project-expanded','lab','true')
    apply('--revision','5','project-set','lab','model','m0')
    apply('--revision','6','project-set','lab','policy','readOnly')
    doc.write_text('version two')
    assert cmd('project-references','lab')['references'][0]['state']=='changed'
    old=remote.run(root,remote.SHOW,'q23')['registration']
    assert old['port']==2222
    current=dict(old,identity='/nonexistent/fixture/key',known_hosts='/nonexistent/fixture/known')
    print('Xcode remote-host-show',old)
    remote.confirmed(root,dict(current,port=3333),current=current,keep=True)
    view=prefs.show(root)
    print('Xcode settings-show',view['settings'])
    assert view['settings']==dict(prefs.defaults,theme='light',compression='recent',memory=True,rag=True,**{
        'text-size':'large','turn-timeout':600,'show-reasoning':True,'completion-notice':True,
        'suggest-skill-drafts':True,'project-inbox-auto-turn':True,'project-ptc-only':True,
        'threshold-percent':63,'automatic-compression':False,'summary-output':512,'retain-turns':5,
        'shorten-tool-output':True,'omit-history-images':True})
    prefs.review(root,view,'theme','system','send-key','command-return','turn-timeout','0','show-reasoning','false')
    web.public(cmd('web-search-show'),1,True)
    web.public(web.run(root,web.check),1,True,credential='available')
    web.public(web.terminal(root,1,web.rotate,0,key=web.two),2,True)
    print('fixture web-search-check available + web-search-key rev 2')
    web.public(cmd('web-search-show'),2,True)
    gui('read')
    assert not workspace()['bound']
    assert cmd('project-references','lab')['references'][0]['baselineSHA']==sha(doc)
    assert remote.run(root,remote.LIST)['total']==0
    web.public(cmd('web-search-show'),3,False)
    assert not list(slots.glob('exa:*'))
    rev=str(project()['revision'])
    apply('--revision',rev,'session-project','first','lab')
    gui('move')
    assert workspace()['project']=='lab'
    assert read(root,'chats.workspace.get',chat='first')['path']==str(base/'moved')
    (base/'moved').rename(base/'lab')
    assert not project()['available']
    apply('--revision',str(project()['revision']),'project-rebind','lab',str(base/'lab'))
    cmd('--revision',str(project()['revision']),'session-add','archived-lab','归档测试','lab')
    cmd('session-archive','archived-lab')
    gui('delete')
    ws_invoke(root,'project-show','lab',code=1)
    rows=cmd('session-search','limit','10')['chats']
    assert {row['id'] for row in rows}=={'second','third'}
    assert doc.read_text()=='version two'
    assert all(b'SYNTHETIC-EXA-' not in p.read_bytes() for p in root.rglob('*') if p.is_file())
    print('PASS 4 次生产 Swift 方法宿主与原包 CLI 同身份换端，磁盘文件及其他聊天保留，凭据未落库')

with tempfile.TemporaryDirectory(dir=work) as tmp:
    run(Path(tmp))

for mode in ('keep','archive'):
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        root=workspace_ready(Path(tmp),history=True)
        remaining=Path(tmp)/'remaining'
        remaining.mkdir()
        ws_invoke(root,'project-add','remain','保留项目',str(remaining))
        before=read(root,'chat.messages',chat='origin')
        result=ws_apply(root,'--revision','1','project-remove','proj',mode)
        assert result['sessions']==4 and result['removed']
        print('Xcode project-remove',result)
        subprocess.run([str(host),str(root),mode],cwd=tmp,check=True,timeout=25)
        assert read(root,'chat.messages',chat='origin')==before
        print('PASS 原聊天 4 条消息完全一致',mode,len(before))
