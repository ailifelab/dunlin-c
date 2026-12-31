"""原包直连隔离项目。逐次人工核对写入，禁止自动批准或重发。"""
import json, os, secrets, sqlite3, subprocess, sys, time, uuid
from pathlib import Path

app=Path(sys.argv[1]).resolve(strict=True)
family=sys.argv[2]
assert __debug__ and sys.platform=="darwin" and family in ("kimi","deepseek")
assert app.name=="Dunlin Copilot.app" and app.parent.name=="Debug"
subprocess.run(["codesign","--verify","--deep","--strict",app],check=True)
root=Path.home()/"Library/Application Support/Dunlin C"
cmd=[app/"Contents/MacOS/dunlin","--desktop-data",root,"--json"]
def call(*args,text=None):
    p=subprocess.run(cmd+list(args),input=(text or "").encode(),capture_output=True,timeout=35)
    if p.returncode:
        print("command failure",args[0],p.returncode,[word for word in ("busy","length","model","identity","budget","selection","protocol","empty","owner","invalid","limit","context","credential") if word in (p.stdout+p.stderr).decode(errors="replace").lower()])
        raise RuntimeError("调用未确认，不重发")
    return json.loads(p.stdout)
identity=call("identity-current")["identity"]
cmd.extend(["--identity",identity])
inv=call("providers")
route=next(p for p in inv["providers"] if p.get("authentication")==family+"-account")
profile=next(m for m in inv["models"] if m.get("providerID")==route["id"] and m["model"]==("k3.1-pro" if family=="kimi" else "deepseek-flash"))
model=profile["id"]
detail=call("model",route["id"],model)["profile"]
assert detail["model"]==profile["model"] and detail["providerID"]==route["id"]
print(family,profile["model"],"window",detail.get("contextLimit"),"budget",detail.get("contextBudget"))
def view(name):
    return sqlite3.connect((root/(name+".sqlite")).as_uri()+"?mode=ro",uri=True)
work=Path(sys.argv[3]).resolve(strict=True)
assert work.parent==Path('/private/tmp') and work.name.startswith('dunlin-q28-')
project="q28"+work.name[-8:]
assert not detail.get('contextBudget') and detail.get('contextLimit')==dict(kimi=262144,deepseek=1048576)[family] and sys.stdin.isatty()
case=sys.argv[4]
assert case in ('python','shell','scoped','multi','chain')
base=work/'q30-fixture'
base.mkdir(exist_ok=True)
big=base/'unrelated.bin'
if not big.exists():
    with big.open('xb') as f:f.truncate(80*1024**3)
before=big.stat()
assert before.st_size==80*1024**3 and not before.st_blocks
label='q30-'+secrets.token_hex(5)
directory=work/label
directory.mkdir()
marker=secrets.token_hex(8)
(directory/'source.txt').write_text(marker)
script=directory/'verify.py'
script.write_text("""from pathlib import Path
p=Path(__file__).parent
with (p/'result.txt').open('x') as f:f.write((p/'source.txt').read_text())
print('CHECK-'+(p/'source.txt').read_text())
""")
args=dict(executable="/Library/Developer/CommandLineTools/usr/bin/python3",argv=["-B",str(script)])
if case=='multi':
    sibling=work/(label+'-data')
    sibling.mkdir()
    paths=[label]
    for i in range(20):
        page=sibling/('input-%02d'%i)
        page.write_text(secrets.token_hex(4))
        paths.append(str(page.relative_to(work)))
    (sibling/'excluded').write_text('not selected')
    args['workspace_inputs']=paths
    script.write_text("""from pathlib import Path
p=Path(__file__).parent
data=p.parent/(p.name+'-data')
assert not (data/'excluded').exists()
assert not (p.parent/'q30-fixture').exists()
values=[(data/('input-%02d'%i)).read_text() for i in range(20)]
with (p/'result.txt').open('x') as f:f.write((p/'source.txt').read_text())
print('CHECK-'+(p/'source.txt').read_text())
""")
if case=='shell':
    script=directory/'verify.sh'
    script.write_text('set -eu\nset -C\np=$(dirname "$0")\ncat "$p/source.txt" >"$p/result.txt"\nprintf "CHECK-"\ncat "$p/result.txt"\n')
    args=dict(executable="/bin/sh",argv=[str(script)])
if case=='scoped':
    args=dict(executable='/bin/sh',argv=['-c',f'set -C; cat {label}/source.txt > {label}/result.txt && cat {label}/result.txt'],workspace_inputs=[label])
print("workspace",work,"unrelated bytes",before.st_size,"expected",args,"expected code",marker)
prompt="Use exec exactly once with these literal arguments: "+json.dumps(args)+". No other tools. Never retry even if failed. If successful return only the 16-character hexadecimal code in its output. Otherwise say FAILED."
if case=='chain':
    script.write_text(script.read_text().split("print(")[0]+"print('READY')\n")
    follow=dict(executable="/bin/sh",argv=["-c",f"set -C; cat {label}/result.txt > {label}/final.txt && cat {label}/final.txt"],workspace_inputs=[label+"/result.txt"])
    print("expected follow-up",follow)
    prompt=("Use exec once with "+json.dumps(args)+". Only if the output says READY, use exec once with "+
        json.dumps(follow)+". Do not repeat either call. No other tools. Return only the hex code from the second output, or FAILED.")
task=call("--terminal-approval","--stdin","start",route["id"],model,"q30-"+str(uuid.uuid4()),project,text=prompt)["data"]["id"]
subprocess.run(cmd[:3]+["review",task],timeout=240)
row=call("status",task)["data"]
assert row["bound_model_id"]==model and row["bound_project_id"]==project
with view('conversations') as db:
    records=db.execute('select name,stage,outcome,execution_ms,result from tool_records where chat=? order by id',(row['chat_id'],)).fetchall()
    print('task',row['state'],'reply exact',row.get('text','').strip()==marker, 'receipts',[r[:4] for r in records])
    for r in records:print('result',str(r[4])[:420])
    assert len(records)==(2 if case=='chain' else 1)
    assert all(r[:3]==('exec','committed','completed') for r in records)
    if case=='chain':
        assert 'READY' in records[0][4] and marker not in records[0][4]
        assert 'workspace_inputs=explicit_only' in records[1][4]
        assert (directory/'final.txt').read_text()==marker
    scope='explicit_only' if case in ('multi','scoped') else 'script_directory_only'
    assert 'workspace_inputs='+scope in str(records[0][4])
    assert row['state']=='completed'  and row['text'].strip()==marker
    assert (directory/'result.txt').read_text()==marker
    assert (directory/'source.txt').read_text()==marker and big.stat()==before
print('PASS each command completed once, writeback exact, unrelated sparse file untouched, model continued')
