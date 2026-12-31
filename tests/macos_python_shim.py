"""用原签名 Command、回环脚本和独立项目核对 Python 启动器失败后的独立写入和清单结算。禁止访问用户配置或审批未知请求。"""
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
    raise SystemExit('用法：python3 -B tests/macos_python_shim.py <Debug 应用> <测试 SDK> <build 下已有的独立输出目录>')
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
before = b'before\n'
after = b'once-before\n'
identifier='com.apple.dt.xcode_select.tool-shim-public'
identity=subprocess.check_output(['/usr/bin/codesign','-dv','--verbose=2','/usr/bin/python3'],stderr=subprocess.STDOUT,text=True)
assert 'Identifier='+identifier in identity.splitlines()
heredoc="""python3 - <<'PY'
from pathlib import Path
p = Path('target.txt')
p.write_bytes(b'once-' + p.read_bytes())
PY"""
sed="sed -i '' 's/^/once-/' target.txt"
check='cat target.txt'
scope=dict(expected_sha256={'target.txt':sha(before)},workspace_inputs=['target.txt'])
prompt='只更新隔离项目中 target.txt 一次。Python 启动器不可用时验证未修改后用相对路径的 sed，复读文件并完成清单。'
conclusion='回读确认 target.txt 仅更新一次。'


def todo(done):
    return dict(todos=[dict(content='更新目标一次',status='completed' if done else 'in_progress'),
                       dict(content='回读核对结果',status='completed' if done else 'pending')])


actions={'plan':('todo_write',todo(False)), 'read':('shell',dict(command=check)),
         'python':('shell',dict(command=heredoc,**scope)), 'sed':('shell',dict(command=sed,**scope)),
         'verify':('shell',dict(command=check)), 'finish':('todo_write',todo(True))}


def receipt(text):
    text=text or ''
    return dict(digest=sha(text.encode()),xcrun='xcrun' in text.lower(),
                not_started='not started' in text.lower(),
                unavailable=text.startswith('Tool not executed. ') and 'Continue without this tool.' in text,
                shim_denied='xcrun: error: cannot be used within an App Sandbox' in text,
                scope='workspace_inputs=explicit_only' in text.splitlines(),
                exit_code=next((int(l[10:]) for l in text.splitlines()
                    if l.startswith('exit_code=') and l[10:].isdigit()),None))


def exercise(case):
    target=case.work/'target.txt'
    target.write_bytes(before)
    guest=case.state/'workspace-guest'
    sent=[]
    received={}
    at_failure={}
    verified=[]
    def inspect_journal():
        attempts=list((guest/'tasks').glob('*'))
        starts=list((guest/'journal').glob('start-*'))
        return dict(attempts=len(attempts),starts=len(starts),
            published=len(list((guest/'journal').glob('step-*'))),
            settled=all(f.read_bytes().endswith(b'S') and (guest/'tasks'/f.name[6:]).is_dir() for f in starts),
            clean=not any((a/'job').exists() or (a/'host').exists() for a in attempts))

    def propose(call):
        assert call not in sent and list(actions)[len(sent)]==call
        sent.append(call)
        name,args=actions[call]
        return tool(call,name,**args)

    def respond(messages,tools):
        if not sent and messages[-1]['role']=='user' and messages[-1]['content']==prompt:
            assert {'todo_write','shell'}<=set(tools)
            return propose('plan')
        msg=next((m for m in reversed(messages) if m.get('role')=='tool'),{})
        key=msg.get('tool_call_id')
        if sent and key==sent[-1] and key not in received:
            text=msg.get('content') or ''
            received[key]=receipt(text)
            if key=='plan':return propose('read')
            if key in ('read','verify'):
                row=json.loads(text)
                wanted=before if key=='read' else after
                if (row.get('output')==wanted.decode() and row.get('sha256')==sha(wanted) and
                    row.get('execution')=='bounded_read_observation' and row.get('effectApplied') is False and
                    target.read_bytes()==wanted):
                    verified.append(sha(wanted))
                    return propose('python' if key=='read' else 'finish')
            if key=='python':
                info=received[key]
                at_failure.update(inspect_journal(),unchanged=target.read_bytes()==before)
                # 两代候选均只接受已证实的启动器错误。已修改、部分发布或未知结果都不得再写。
                blocked=(info['not_started'] and info['unavailable'] and not at_failure['starts']) or (
                    info['shim_denied'] and info['exit_code'] not in (None,0) and at_failure['settled'])
                if (info['xcrun'] and blocked and at_failure['unchanged'] and not at_failure['published']):
                    return propose('sed')
            if key=='sed' and received[key]['exit_code']==0 and received[key]['scope']:
                return propose('verify')
        return answer(conclusion if sent and sent[-1]=='finish' else '本次操作无法确认，停止。')

    case.respond=respond
    case.resolve=lambda _:answer('{"decision":"deny","reason":"禁止额外动作"}')
    with case.owner():
        task=case.follow('python-shim',prompt)
        status=case.wait(task,timeout=35)
        if status['state']=='waiting_approval':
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
    approvals=[]
    for g in grants:
        exact=next((k for k in ('python','sed') if g.get('tool')=='shell' and json.loads(g['arguments'])==actions[k][1]),None)
        approvals.append(dict(id=exact,allowed=g.get('allowed'),via=g.get('authorization',{}).get('via')))
    journal=inspect_journal()
    final=status.get('text') or ''
    data=dict(state=status['state'],diagnostic=(status.get('diagnostic') or {}).get('status'),
              shim_identifier=identifier,shim_sha256=digest(Path('/usr/bin/python3')),sent=sent,received=received,
              at_failure=at_failure,records=records,approvals=approvals,journal=journal,verified=verified,
              requests=len(case.requests),errors=len(case.errors),reviews=len(case.reviews),
              checklist_complete='2/2' in final,conclusion=conclusion in final,
              erroneous_block='变更操作失败' in final or '任务未完成' in final,
              target='once' if target.read_bytes()==after else 'unchanged' if target.read_bytes()==before else 'unexpected',
              saved_status=saved.get('status'),owner_closed=not (case.state/'command-server.json').exists())
    ok=sent==list(actions)==[r['id'] for r in records] and not case.reviews and not case.errors
    ok=ok and all(r['exact'] for r in records) and all(r['stage']=='committed' and r['outcome']=='completed'
             for r in records if r['id']!='python')
    ok=ok and records[2]['stage']=='not_executed' and not records[2]['granted'] and not records[2]['started']
    ok=ok and received['python']['not_started'] and received['python']['unavailable'] and received['python']['xcrun']
    ok=ok and at_failure==dict(unchanged=True,starts=0,attempts=0,published=0,settled=True,clean=True)
    ok=ok and approvals==[dict(id='sed',allowed=True,via='host_policy')] and records[3]['granted'] and records[3]['same_receipt']
    ok=ok and verified==[sha(before),sha(after)] and journal==dict(starts=1,attempts=1,published=1,settled=True,clean=True)
    ok=ok and data['state']=='completed' and data['checklist_complete'] and data['conclusion'] and not data['erroneous_block']
    data['pass']=bool(ok and data['owner_closed'] and data['target']=='once')
    return data


os.environ['DUNLIN_COMMAND_KEEP']=str(root/'case')
try:
    with contextlib.redirect_stdout(io.StringIO()),contextlib.redirect_stderr(io.StringIO()):
        with project('shim') as case:data=exercise(case)
except Exception as error:
    data=dict(error=type(error).__name__,locations=[(Path(f.filename).name,f.lineno)
        for f in traceback.extract_tb(error.__traceback__)],**{'pass':False})
(root/'result.json').write_text(json.dumps(data,indent=2)+'\n')
print({k:v for k,v in data.items() if k in ('state','target','sent','at_failure','approvals','journal',
      'pass','error','locations','checklist_complete','erroneous_block','conclusion')},flush=True)
assert inputs=={str(f):digest(f) for f in artifacts}
(root/'status').write_text('pass\n' if data['pass'] else 'fail\n')
sys.exit(0 if data['pass'] else 1)
