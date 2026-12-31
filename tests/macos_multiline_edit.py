"""用原签名 Command、回环脚本和独立项目核对单引号多行脚本的快照路径。禁止访问用户配置或审批未知请求。"""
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
    raise SystemExit('用法：python3 -B tests/macos_multiline_edit.py <Debug 应用> <测试 SDK> <build 下已有的独立输出目录>')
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
# 替换串里是实际换行。BSD sed 使用反斜线转义该换行，Perl 使用原始换行。
cases = {
    'sed': ("sed -i '' -e 's/^before$/once-" + chr(92) + "\nbefore/'", "sed -i '' 's/^/once-/'"),
    'perl': ("perl -0777 -i -pe 's/before/once-\nbefore/s'", "perl -0777 -i -pe 's/^/once-/'"),
}


def run_case(case, name, script, variant):
    target=case.work/'target.txt'
    target.write_bytes(before)
    other=case.work/'other.txt'
    other.write_bytes(b'unselected\n')
    path='target.txt' if variant=='relative' else str(target)
    operand=path if variant=='bare' else "'"+path+"'"
    expected={'command':script+' '+operand,'expected_sha256':{'target.txt':sha(before)},'workspace_inputs':['target.txt']}
    after=b'once-before\n' if variant=='single' else b'once-\nbefore\n'
    assert script.count('\n')==int(variant!='single')
    prompt='只核对隔离项目中的 target.txt 并按固定版本修改一次，不得重试或执行其他操作。'
    sent=[]
    receipts=[]
    def respond(messages, tools):
        last=messages[-1]
        if not sent and last['role']=='user' and last['content']==prompt and 'shell' in tools:
            sent.append('read')
            return tool('read','shell',command='cat target.txt')
        if last['role']=='tool' and sent and last.get('tool_call_id')==sent[-1]:
            if sent==['read']:
                observed=json.loads(last['content'])
                if observed.get('sha256')==sha(before) and observed.get('output')==before.decode():
                    sent.append('edit')
                    return tool('edit','shell',**expected)
            elif sent==['read','edit']:
                receipts.append(sha(last['content'].encode()))
        return answer('收到，停止。')
    case.respond=respond
    case.resolve=lambda _:answer('{"decision":"deny","reason":"禁止额外动作"}')
    with case.owner():
        task=case.follow('multiline-'+name,prompt)
        state=case.wait(task,timeout=35)
        if state['state']=='waiting_approval':
            case.call('cancel',task)
            state=case.wait(task,states=('cancelled',))
        rows=case.query('SELECT name,call_id,stage,outcome,arguments,grant_id,started,result FROM tool_records ORDER BY id')
        grants=case.read('grants.list',chat='project-agent')
    guest=case.state/'workspace-guest'
    starts=list((guest/'journal').glob('start-*'))
    attempts=list((guest/'tasks').glob('*'))
    writes=len(list((guest/'journal').glob('step-*')))
    settled=all(f.read_bytes().endswith(b'S') and (guest/'tasks'/f.name[6:]).is_dir() for f in starts)
    clean=not any((a/'job').exists() or (a/'host').exists() for a in attempts)
    edit=rows[1] if len(rows)==2 else ('','','','',None,None,None,'')
    result=edit[7] or ''
    exact=len(grants)==1 and grants[0].get('tool')=='shell' and json.loads(grants[0]['arguments'])==expected
    actual=target.read_bytes()
    lines=[l for l in result.splitlines() if l in ('exit_code=0','exit_code=1','exit_code=2','exit_code=127','workspace_inputs=explicit_only')]
    data=dict(name=name,state=state['state'],sent=sent,requests=len(case.requests),reviews=len(case.reviews),
        errors=len(case.errors),rows=len(rows),stage=edit[2],outcome=edit[3],lines=lines,
        denied='Operation not permitted' in result or 'Permission denied' in result,
        script=script,operand=variant,version=sha(before),command_sha256=sha(expected['command'].encode()),
        exact_record=bool(edit[4] and json.loads(edit[4])==expected),grants=len(grants),exact_grant=exact,
        via=[g.get('authorization',{}).get('via') for g in grants],allowed=[g.get('allowed') for g in grants],
        receipt_sha256=sha(result.encode()),same_receipt=receipts==[sha(result.encode())],
        starts=len(starts),attempts=len(attempts),published=writes,settled=settled,clean=clean,
        target='once' if actual==after else 'before' if actual==before else 'unexpected',
        other_unchanged=other.read_bytes()==b'unselected\n',owner_closed=not (case.state/'command-server.json').exists())
    ok=not case.errors and not case.reviews and sent==['read','edit'] and len(rows)==2
    ok=ok and rows[0][:4]==('shell','read','committed','completed') and not rows[0][5]
    ok=ok and edit[:4]==('shell','edit','committed','completed') and edit[5] and edit[6]
    ok=ok and exact and data['exact_record'] and data['allowed']==[True] and data['via']==['host_policy']
    ok=ok and lines==['exit_code=0','workspace_inputs=explicit_only'] and data['same_receipt']
    ok=ok and state['state']=='completed' and actual==after and data['other_unchanged'] and data['owner_closed']
    data['pass']=bool(ok and len(starts)==len(attempts)==writes==1 and settled and clean)
    return data


results=[]
for variant in ('quoted','bare','relative','single'):
    for program,(multi,single) in cases.items():
        name=program+'-'+variant
        os.environ['DUNLIN_COMMAND_KEEP']=str(root/name)
        try:
            with contextlib.redirect_stdout(io.StringIO()),contextlib.redirect_stderr(io.StringIO()):
                with project('fixed-'+name) as case:
                    data=run_case(case,name,single if variant=='single' else multi,variant)
        except Exception as error:
            data=dict(name=name,error=type(error).__name__,locations=[(Path(f.filename).name,f.lineno)
                for f in traceback.extract_tb(error.__traceback__)],**{'pass':False})
        results.append(data)
        (root/(name+'.json')).write_text(json.dumps(data,indent=2)+'\n')
        print(name,data.get('state'),data.get('target'),data.get('starts'),data.get('published'),data.get('denied'),data.get('pass'),data.get('error',''),data.get('locations',''),flush=True)
        if 'error' in data or data.get('errors') or data.get('target')=='unexpected':break
assert inputs=={str(f):digest(f) for f in artifacts}
success=len(results)==8 and all(r['pass'] for r in results)
(root/'status').write_text('pass\n' if success else 'fail\n')
sys.exit(0 if success else 1)
