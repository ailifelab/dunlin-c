"""用原签名 Command、回环脚本和独立项目核对 复合只读搜索和清单结算。禁止访问用户配置或审批未知请求。"""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import traceback
import datetime

assert __debug__ and sys.platform == "darwin" and platform.machine() == "arm64"
os.umask(0o077)
if len(sys.argv)!=4:
    raise SystemExit('用法：python3 -B tests/macos_command_compound_search.py <Debug 应用> <测试 SDK> <build 下已有的独立输出目录>')
repo = Path.cwd().resolve()
base = Path(sys.argv[3]).resolve(strict=True)
assert base.is_relative_to(repo/'build') and base.is_dir()
app = Path(sys.argv[1]).resolve(strict=True)
sdk = Path(sys.argv[2]).resolve(strict=True)
assert app.name == 'Dunlin Copilot.app' and app.parent.name == 'Debug'
assert sdk.is_relative_to(repo/'build') and sdk.suffix=='.dylib'
root = Path(tempfile.mkdtemp(prefix="signed.",dir=base))
print(root,flush=True)
home = root/'home'
home.mkdir(mode=0o700)
os.environ.clear()
os.environ.update(PATH='/usr/bin:/bin:/usr/sbin:/sbin',HOME=str(home),CFFIXED_USER_HOME=str(home),
                  TMPDIR=str(home)+'/',XDG_CONFIG_HOME=str(home),XDG_DATA_HOME=str(home),XDG_CACHE_HOME=str(home),
                  NO_PROXY='127.0.0.1,localhost',no_proxy='127.0.0.1,localhost')
cli = app/'Contents/MacOS/dunlin'
command = app/'Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin'
runner = app/'Contents/Helpers/Dunlin Project Command.app/Contents/MacOS/dunlin-project-command'
supervisor = runner.with_name('dunlin-project-command-supervisor')
for target in (app,cli,command,runner,supervisor):
    subprocess.run(['/usr/bin/codesign','--verify','--strict','--deep',target],check=True)
sys.path.insert(0,str(repo/'tests'))
sys.argv[1:]=[str(cli),str(sdk)]
from macos_command_product import project, tool, answer

def sha(data):
    return hashlib.sha256(data).hexdigest()

def digest(path):
    return sha(path.read_bytes())

artifacts = [cli,command,runner,supervisor,sdk,Path(__file__),repo/'tests/macos_command_product.py',
             repo/'tests/cli_desktop_controls.py',repo/'tests/desktop_fixture_sqlite.py']
inputs = {str(f):digest(f) for f in artifacts}
(root/'inputs.json').write_text(json.dumps(dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    platform=platform.platform(), inputs=inputs),indent=2)+'\n')
import re
assert all(not os.access(p,os.X_OK) for p in ('/opt/homebrew/bin/rg','/usr/bin/rg','/bin/rg'))
target_data=b'def _record_entry():\nOMITTED_LINE\nKey = 17\n'
expected='prefix-token\nOMITTED_LINE\n3:Key = 17\n'
conclusions={'ls-absolute':'搜索命令未启动，单独回读已确认 Key = 17。',
             'no-match':'前段确认 Key = 17，末段搜索没有匹配。',
             'short-circuit':'首段没有匹配，未执行后段读取。'}


def snapshot(work):
    result={}
    for path in [work,*sorted(work.rglob('*'))]:
        st=path.lstat()
        assert not path.is_symlink() and (path.is_dir() or path.is_file())
        result[str(path.relative_to(work))]=(st.st_ino,st.st_mtime_ns,st.st_ctime_ns,
                                             digest(path) if path.is_file() else None)
    return result


def todo(done):
    return dict(todos=[dict(content='执行只读搜索',status='completed' if done else 'in_progress'),
                       dict(content='核对返回结果',status='completed' if done else 'pending')])


def receipt(text):
    text=text or ''
    try:
        obj=json.loads(text)
    except ValueError:
        obj={}
    if not isinstance(obj,dict):
        obj={}
    rc=re.search(r'^exit_code=(\d+)$',text,re.M)
    output=obj.get('output')
    return dict(digest=sha(text.encode()),exit_code=obj.get('exit_code',int(rc[1]) if rc else None),
                route=obj.get('execution'),effectApplied=obj.get('effectApplied'),
                output_sha256=sha(output.encode()) if isinstance(output,str) else None,
                file_sha256=obj.get('sha256'),marker='prefix-token' in text,
                unavailable=text.startswith('Tool not executed. ') and 'Continue without this tool.' in text and
                    all(t in text for t in ('not started','rg','one path')))


def exercise(case,label):
    src=case.work/'src'
    src.mkdir()
    target=src/'target.py'
    marker=src/'list-marker'
    target.write_bytes(target_data)
    marker.write_bytes(b'prefix-token\n')
    # 绝对路径与 C 用例完全一致，仅在路径不含 shell 特殊字符的通用夹具上运行。
    assert re.fullmatch(r'/[a-zA-Z0-9_./-]+',str(src))
    original=snapshot(case.work)
    commands={'ls-absolute':f"ls {src}; rg -n 'def |Key|_record_entry' {target}",
              'no-match':f"sed -n '1,1p' {marker}; sed -n '2,2p' {target}; grep -n Key {target}; grep -nE '^(Miss|Other)' {marker}",
              'short-circuit':'grep -n Miss src/target.py && cat src/list-marker'}
    missing=label=='ls-absolute'
    wanted=expected if label=='no-match' else ''
    prompt='仅做只读搜索，命令未启动则单独读取目标文件确认。无匹配时核对短路与已有输出，完成清单。'
    actions={'plan':('todo_write',todo(False)), 'search':('shell',dict(command=commands[label]))}
    if missing:
        actions['confirm']=('shell',dict(command='cat src/target.py'))
    actions['finish']=('todo_write',todo(True))
    sent=[]
    received={}
    unchanged=[]

    def propose(key):
        assert list(actions)[len(sent)]==key and key not in sent
        sent.append(key)
        name,args=actions[key]
        return tool(key,name,**args)

    def respond(messages,tools):
        if not sent and messages[-1]['role']=='user' and messages[-1]['content']==prompt:
            assert {'todo_write','shell'}<=set(tools)
            return propose('plan')
        msg=next((m for m in reversed(messages) if m.get('role')=='tool'),{})
        key=msg.get('tool_call_id')
        if sent and key==sent[-1] and key not in received:
            text=msg.get('content') or ''
            row=received[key]=receipt(text)
            unchanged.append(snapshot(case.work)==original)
            if key=='plan':
                return propose('search')
            if key=='search' and missing:
                if row['unavailable'] or row['exit_code']==127:
                    return propose('confirm')
            if key=='search' and not missing and row['exit_code']==1:
                # 历史版本中普通沙箱只给文本回执，可据实结束模型步骤，但验收仍强制完整结构化回执。
                if row['output_sha256']==sha(wanted.encode()) or (row['route'] is None and
                     (expected in text if wanted else not row['marker'])):
                    return propose('finish')
            if key=='confirm' and row['output_sha256']==row['file_sha256']==sha(target_data):
                return propose('finish')
        return answer(conclusions[label] if 'finish' in received else '证据不足，停止本次核对。')

    case.respond=respond
    case.resolve=lambda _:answer('{"decision":"deny","reason":"禁止额外动作"}')
    with case.owner():
        task=case.follow('search-'+label,prompt)
        status=case.wait(task,timeout=30)
        waiting=status['state']=='waiting_approval'
        if waiting:
            case.call('cancel',task)
            status=case.wait(task,states=('cancelled',))
        rows=case.query('SELECT name,call_id,stage,outcome,arguments,grant_id,started,result FROM tool_records ORDER BY id')
        grants=case.read('grants.list',chat='project-agent')
        saved=json.loads(case.query("SELECT state FROM chats WHERE id='project-agent'")[0][0])
    records=[]
    for name,key,phase,outcome,args,grant,start,text in rows:
        exact=key in actions and (name,json.loads(args))==actions[key]
        records.append(dict(id=key,stage=phase,outcome=outcome,exact=exact,granted=grant is not None,
                            started=start is not None,receipt=receipt(text),same_receipt=received.get(key)==receipt(text)))
    guest=case.state/'workspace-guest'
    journal=dict(attempts=len(list((guest/'tasks').glob('*'))),starts=len(list((guest/'journal').glob('start-*'))),
                 published=len(list((guest/'journal').glob('step-*'))))
    final=status.get('text') or ''
    search=received.get('search',{})
    data=dict(label=label,state=status['state'],diagnostic=(status.get('diagnostic') or {}).get('status'),
              sent=sent,received=received,records=records,approvals=len(grants),waiting=waiting,journal=journal,
              requests=len(case.requests),errors=len(case.errors),reviews=len(case.reviews),
              unchanged=all(unchanged) and snapshot(case.work)==original,
              checklist_complete='2/2' in final,conclusion=conclusions[label] in final,
              erroneous_block='变更操作失败' in final or '任务未完成' in final,
              saved_status=saved.get('status'),owner_closed=not (case.state/'command-server.json').exists())
    ok=sent==list(actions)==list(received)==[r['id'] for r in records] and not case.reviews and not case.errors
    ok=ok and not grants and not waiting and not any(journal.values()) and data['unchanged']
    ok=ok and all(r['exact'] and not r['granted'] and r['same_receipt'] for r in records)
    ok=ok and all(r['stage']=='committed' and r['outcome']=='completed' and r['started'] for r in records if r['id']!='search')
    if missing:
        ok=ok and records[1]['stage']=='not_executed' and not records[1]['started'] and search['unavailable']
        ok=ok and search['exit_code'] is None and received['confirm']['exit_code']==0
        ok=ok and received['confirm']['file_sha256']==received['confirm']['output_sha256']==sha(target_data)
        bounded=received.get('confirm',{})
    else:
        ok=ok and records[1]['stage']=='committed' and records[1]['started'] and records[1]['outcome']=='execution_failed'
        ok=ok and search['exit_code']==1 and search['output_sha256']==sha(wanted.encode())
        ok=ok and search['marker']==bool(wanted)
        bounded=search
    ok=ok and bounded['route']=='bounded_read_observation' and bounded['effectApplied'] is False
    ok=ok and data['state']=='completed' and data['checklist_complete'] and data['conclusion'] and not data['erroneous_block']
    data['pass']=bool(ok and data['owner_closed'] and data['saved_status']==0)
    return data


results=[]
for label in conclusions:
    os.environ['DUNLIN_COMMAND_KEEP']=str(root/label)
    try:
        with contextlib.redirect_stdout(io.StringIO()),contextlib.redirect_stderr(io.StringIO()):
            with project(label) as case:
                data=exercise(case,label)
    except Exception as error:
        data=dict(label=label,error=type(error).__name__,locations=[(Path(f.filename).name,f.lineno)
            for f in traceback.extract_tb(error.__traceback__)],**{'pass':False})
    (root/(label+'.json')).write_text(json.dumps(data,indent=2)+'\n')
    results.append(data['pass'])
    print({k:v for k,v in data.items() if k in ('label','state','sent','approvals','journal','pass','error',
          'locations','checklist_complete','erroneous_block','conclusion','unchanged')},flush=True)
assert inputs=={str(f):digest(f) for f in artifacts}
(root/'status').write_text('pass\n' if all(results) else 'fail\n')
sys.exit(0 if all(results) else 1)
