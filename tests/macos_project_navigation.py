"""复用现有验收目录，第二个项目只在独立数据根内登记。只允许两个无工具回环请求。"""
import http.server
import json
from pathlib import Path
import os
import sqlite3
import sys
import threading
import time

# 兼容其他 macOS 实窗夹具的命令、库、主程序、辅助功能工具参数顺序。
assert __debug__ and sys.platform == 'darwin'
root = Path(__file__).resolve().parents[1]
base = root / 'build/macos-acceptance'
assert base.resolve() == base and (base/'.dunlin-acceptance').read_text().strip() == 'DunlinCopilot-Acceptance-v1'
cli, library, gui, ax, folder, dest = (Path(a).resolve() for a in sys.argv[1:])
assert (root/'build') in folder.parents and folder != base
assert (root/'reports') in dest.parents
assert cli.is_file() and library.is_file() and gui.name == 'Dunlin Copilot' and ax.is_file()
dest.mkdir()
from macos_acceptance_project import workspace
from macos_owned_gui import window
from cli_desktop_controls import sdk
folder.mkdir()
data=folder/'state'
data.mkdir()
peer=folder/'second'
peer.mkdir()
assert (base/'files').resolve()==base/'files'
requests=[]
ready=[threading.Event(),threading.Event()]
release=[threading.Event(),threading.Event()]
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self,*a):pass
    def do_POST(self):
        assert self.client_address[0]=='127.0.0.1' and not self.headers.get('Authorization')
        data=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        prompt=next(m['content'] for m in reversed(data['messages']) if m['role']=='user')
        assert data['stream'] and prompt in ('CHECK_ALPHA','CHECK_BETA')
        idx=['CHECK_ALPHA','CHECK_BETA'].index(prompt)
        assert prompt not in requests
        requests.append(prompt)
        self.send_response(200)
        self.send_header('Content-Type','text/event-stream')
        self.end_headers()
        self.wfile.flush()
        ready[idx].set()
        assert release[idx].wait(90)
        answer=dict(choices=[dict(index=0,delta=dict(role='assistant',content='DONE_'+prompt),finish_reason='stop')])
        self.wfile.write(b'data: '+json.dumps(answer).encode()+b'\n\ndata: [DONE]\n\n')
def check(name,*has,absent=()):
    last=''
    for _ in range(10):
        last=run('dump')
        if all(x in last for x in has) and not any(x in last for x in absent):break
        time.sleep(.15)
    (dest/(name+'.ax')).write_text(last)
    assert all(x in last for x in has) and not any(x in last for x in absent),(name,has,absent)
    print('PASS',name,last.splitlines()[0],requests,flush=True)
def click(name):
    value=run('press',name)
    assert value=='0',(name,value)
def enabled(name,flag):
    assert run('enabled',name)==str(int(flag)),(name,flag)
    print('ENABLED',name,flag,flush=True)
def send(i):
    prompt=['CHECK_ALPHA','CHECK_BETA'][i]
    assert run('set','输入消息',prompt)=='0'
    check('input'+str(i),prompt,'chat.send')
    click('chat.send')
    assert ready[i].wait(9)
    check('running'+str(i),'chat.stop',prompt)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Model) as server:
    route=dict(endpoint='http://127.0.0.1:%d/v1'%server.server_port,protocolName='chat',authentication='none')
    with workspace(data) as (store,call):
        call('config.save',providers=[dict(route,id='fixture',name='Fixture',routeID='loop')],models=[dict(route,id='model',name='Local',model='local',providerID='fixture',maxOutput=256,contextLimit=65536,contextBudget=32768)],revision=0)
        for pid,work,chat in [('acceptance',base/'files','alpha'),('peer',peer,'beta')]:
            call('projects.create',id=pid,name='Dunlin '+pid,path=str(work),instructions='',model='model',policy='noTools',context=[])
            call('projects.expanded',id=pid,value=pid=='acceptance')
            assert sdk.dc_add_chat(store,chat.encode(),chat.encode(),os.fsencode(work))
            call('chats.update',id=chat,field='model',value='model')
            call('chats.update',id=chat,field='project',value=pid)
    (data/'settings.json').write_text(json.dumps(dict(profileID='model',defaultProfileID='model',theme='system',showReasoning=False)))
    threading.Thread(target=server.serve_forever,daemon=True).start()
    try:
        with window(gui,ax,folder,dest/'start') as (run,expect,process):
            try:
                check('initial','project.disclosure.peer','chat.row.alpha',absent=['chat.row.beta'])
                click('chat.row.alpha')
                check('alpha','chat.input','chat.send')
                send(0)
                click('project.disclosure.peer')
                check('expanded','chat.row.beta','chat.stop')
                enabled('project.home.peer',True)
                enabled('project.settings.peer',False)
                enabled('project.list',True)
                click('project.home.peer')
                check('peer-home','project.chat.beta','project.properties',absent=['project.chat.alpha'])
                enabled('project.properties',False)
                click('project.chat.beta')
                check('beta','chat.send','chat.input',absent=['CHECK_ALPHA','chat.stop'])
                # 在发送前切回仍运行的会话，验证编辑内容不会串入另一个项目。
                assert run('set','输入消息','DRAFT_BETA')=='0'
                check('beta-draft','DRAFT_BETA')
                click('chat.row.alpha')
                check('alpha-draft-free','CHECK_ALPHA','chat.stop',absent=['DRAFT_BETA'])
                click('chat.row.beta')
                check('draft-preserved','DRAFT_BETA','chat.send',absent=['CHECK_ALPHA'])
                send(1)
                click('project.disclosure.acceptance')
                check('collapsed','chat.stop','CHECK_BETA',absent=['chat.row.alpha'])
                click('project.disclosure.acceptance')
                check('expanded-again','chat.row.alpha','chat.stop')
                click('chat.row.alpha')
                check('alpha-running','chat.stop','CHECK_ALPHA',absent=['CHECK_BETA'])
                click('隐藏边栏')
                check('hidden','显示边栏','chat.stop',absent=['chat.row.alpha'])
                click('显示边栏')
                check('visible','chat.row.alpha','chat.row.beta','chat.stop')
                click('project.list')
                check('list','projects.open.peer','projects.open.acceptance')
                enabled('projects.create',False)
                enabled('projects.settings.peer',False)
                click('projects.open.peer')
                check('peer-again','project.chat.beta')
                click('chat.row.beta')
                check('beta-running','chat.stop','CHECK_BETA',absent=['CHECK_ALPHA'])
                release[1].set()
                check('beta-done','DONE_CHECK_BETA',absent=['chat.stop','DONE_CHECK_ALPHA'])
                click('chat.row.alpha')
                check('alpha-still-running','CHECK_ALPHA','chat.stop',absent=['CHECK_BETA'])
                release[0].set()
                check('alpha-done','DONE_CHECK_ALPHA',absent=['chat.stop','DONE_CHECK_BETA'])
            finally:
                for event in release:event.set()
                time.sleep(.5)
        with window(gui,ax,folder,dest/'restart') as (run,expect,process):
            check('both-expanded','chat.row.alpha','chat.row.beta')
            enabled('project.settings.peer',True)
            for chat,name,other in [('beta','BETA','ALPHA'),('alpha','ALPHA','BETA')]:
                click('chat.row.'+chat)
                check('saved-'+chat,'DONE_CHECK_'+name,absent=['chat.stop','CHECK_'+other])
        assert requests==['CHECK_ALPHA','CHECK_BETA']
        with sqlite3.connect((data/'conversations.sqlite').as_uri()+'?mode=ro',uri=True) as db:
            assert db.execute('pragma quick_check').fetchall()==[('ok',)]
            assert db.execute('select count(*) from tool_records').fetchone()==(0,)
            assert db.execute('select count(*) from grant_records').fetchone()==(0,)
        for name in ('start','restart'):
            text=(folder/('app-'+name+'.log')).read_text()
            assert 'reentrant operation' not in text and 'Publishing changes from within view updates' not in text
        print('PASS two independent active projects, reverse completion, no replay')
    finally:
        server.shutdown()
        for f in folder.glob('app-*.log'):
            (dest/f.name).write_bytes(f.read_bytes())
