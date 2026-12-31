"""用原签名 Command、回环脚本和独立项目核对超限重试。禁止访问用户配置或审批未知请求。"""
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
    raise SystemExit('用法：python3 -B tests/macos_snapshot_retry.py <Debug 应用> <测试 SDK> <build 下已有的独立输出目录>')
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
edit = "sed -i '' 's/^/once-/' target.txt"
cases = [('inferred',None),('explicit',['target.txt']),('full',['.']),('stale',None),
         ('missing',['missing.txt']),('excluded',['other.txt'])]

def summarize(raw):
    text=str(raw)
    # 只记录预定义诊断和范围，不保留助手的绝对路径或任意输出。
    known=('无法建立项目快照，命令未启动。请检查目录权限和文件变化，或改用文件读取工具。',
           '项目快照超出限制（1 GiB、10 万项或 64 层），命令未启动。请通过 workspace_inputs 指定所需的项目相对路径，或直接用文件工具读取。命令内切换目录无效，请勿原样重试。',
           '指定的命令输入不存在，命令未启动。请核对 workspace_inputs 中的项目相对路径。',
           'workspace_inputs=explicit_only', 'workspace_inputs=inferred_operands', 'exit_code=0','exit_code=1')
    return dict(lines=[l for l in text.splitlines() if l in known],
                bytes=len(text.encode()),digest=sha(text.encode()),success='exit_code=0' in text.splitlines(),
                inferred='workspace_inputs=inferred_operands' in text,
                explicit='workspace_inputs=explicit_only' in text,
                too_big='1 GiB' in text,preparation_failed='无法建立项目快照' in text,
                missing='指定的命令输入不存在' in text,conflict='file_version_conflict' in text,
                no_start='命令未启动' in text)

def run_case(case,name,scope):
    target=case.work/'target.txt'
    target.write_bytes(before)
    other=case.work/'other.txt'
    other.write_bytes(b'unchanged\n')
    large=case.work/'unrelated.bin'
    with large.open('xb') as f:f.truncate((1<<30)+1)
    old=large.stat()
    assert old.st_size==(1<<30)+1 and not old.st_blocks
    expected=dict(command=edit,expected_sha256={'target.txt':sha(b'old\n' if name=='stale' else before)})
    if scope is not None:expected['workspace_inputs']=scope
    seen=[]
    prompt='在当前隔离测试项目只读取 target.txt，再按指定版本执行一次固定写入。不得重试。'
    def respond(messages,tools):
        msg=messages[-1]
        if msg['role']=='user' and msg['content']==prompt and not seen and 'shell' in tools:
            seen.append('read')
            return tool('read-fixed','shell',command='cat target.txt')
        if msg['role']=='tool' and msg.get('tool_call_id')=='read-fixed' and seen==['read']:
            observed=json.loads(msg['content'])
            if observed.get('sha256')==sha(before) and observed.get('output')==before.decode():
                seen.append('write')
                return tool('write-fixed','shell',**expected)
        if msg['role']=='tool' and msg.get('tool_call_id')=='write-fixed' and seen==['read','write']:
            seen.append(summarize(msg['content']))
        return answer('已收到本次回执，停止。')
    case.respond=respond
    # 服务仅使用预设的项目策略。出现任何额外审批请求立即拒绝，不发送人工批准。
    case.resolve=lambda _:answer('{"decision":"deny","reason":"禁止额外动作"}')
    with case.owner():
        task=case.follow('snapshot-'+name,prompt)
        state=case.wait(task,timeout=35)
        if state['state']=='waiting_approval':
            case.call('cancel',task)
            state=case.wait(task,states=('cancelled',))
        rows=case.query('SELECT name,call_id,stage,outcome,result FROM tool_records ORDER BY id')
        grants=case.read('grants.list',chat='project-agent')
    tasks=case.state/'workspace-guest/tasks'
    journal=case.state/'workspace-guest/journal'
    starts=list(journal.glob('start-*'))
    attempts=list(tasks.glob('*'))
    settled=all(len(f.read_bytes())==21 and f.read_bytes().startswith(b'DGO\x01') and
                f.read_bytes().endswith(b'S') and (tasks/f.name[6:]).is_dir() for f in starts)
    no_scratch=not any((a/'job').exists() or (a/'host').exists() for a in attempts)
    exact=all(g.get('tool')=='shell' and json.loads(g['arguments'])==expected for g in grants)
    unchanged=other.read_bytes()==b'unchanged\n' and large.stat()==old
    actual=target.read_bytes()
    data=dict(name=name,state=state['state'],steps=seen,requests=len(case.requests),reviews=len(case.reviews),
              starts=len(starts),settled=settled,attempts=len(attempts),no_scratch=no_scratch,
              write_steps=len(list(journal.glob('step-*'))),owner_closed=not (case.state/'command-server.json').exists(),
              errors=len(case.errors),grants=len(grants),grants_exact=exact,
              auth=[g.get('authorization',{}).get('via') for g in grants],allowed=[g.get('allowed') for g in grants],
              target='before' if actual==before else 'once' if actual==after else 'unexpected',
              sparse_bytes=old.st_size,sparse_blocks=old.st_blocks,unrelated_unchanged=unchanged,
              rows=[dict(tool=n,id=i,stage=s,outcome=o,receipt=summarize(r)) for n,i,s,o,r in rows])
    write=data['rows'][-1] if len(rows)==2 else {}
    receipt=write.get('receipt',{})
    ok=exact and unchanged and not case.errors and not case.reviews and len(grants)<=1 and len(rows)==2
    ok=ok and [r[1] for r in rows]==['read-fixed','write-fixed'] and seen[:2]==['read','write']
    ok=ok and data['owner_closed'] and no_scratch and settled and len(attempts)==int(name!='stale')
    ok=ok and len(starts)==int(name in ('explicit','inferred','excluded'))
    ok=ok and data['write_steps']==int(name in ('explicit','inferred'))
    ok=ok and rows[0][:4]==('shell','read-fixed','committed','completed')
    if name=='stale':
        ok=ok and write.get('stage')=='not_executed' and not grants and len(seen)==2
    else:
        ok=ok and write.get('stage')=='committed' and data['auth']==['host_policy'] and data['allowed']==[True]
        ok=ok and len(seen)==3 and seen[-1]['digest']==receipt.get('digest')
    if name in ('explicit','inferred'):
        ok=ok and actual==after and state['state']=='completed' and data['allowed']==[True]
        ok=ok and write.get('outcome')=='completed' and receipt.get('success') and receipt.get(name)
    else:
        ok=ok and actual==before and not receipt.get('success') and not receipt.get('inferred')
        if name!='stale':ok=ok and write.get('outcome')=='execution_failed'
        if name=='full':ok=ok and receipt.get('too_big') and receipt.get('no_start')
        if name=='stale':ok=ok and receipt.get('conflict')
        if name=='missing':ok=ok and receipt.get('missing') and receipt.get('no_start')
        if name=='excluded':ok=ok and receipt.get('explicit') and 'exit_code=1' in receipt.get('lines',[])
    data['pass']=bool(ok)
    return data

results=[]
for name,scope in cases:
    os.environ['DUNLIN_COMMAND_KEEP']=str(root/name)
    try:
        with contextlib.redirect_stdout(io.StringIO()),contextlib.redirect_stderr(io.StringIO()):
            with project('fixed-'+name) as case:
                data=run_case(case,name,scope)
    except Exception as error:
        data=dict(name=name,error=type(error).__name__,lines=[(Path(f.filename).name,f.lineno) for f in traceback.extract_tb(error.__traceback__)],**{'pass':False})
        if isinstance(error,PermissionError):data['errno']=error.errno
    results.append(data)
    (root/(name+'.json')).write_text(json.dumps(data,indent=2)+'\n')
    print(name,data.get('state'),data.get('target'),data.get('grants'),data.get('pass'),data.get('error',''),data.get('lines',''),flush=True)
    if 'error' in data or data.get('errors') or data.get('reviews') or not data.get('grants_exact'):break
assert inputs=={str(f):digest(f) for f in artifacts}
success=len(results)==len(cases) and all(r['pass'] for r in results)
(root/'status').write_text('pass\n' if success else 'fail\n')
sys.exit(0 if success else 1)
