"""只对本测试启动的隔离窗口统计真实中文提示，绝不点击恢复、发送或审批。"""
import os, sys, time, json, subprocess, tempfile
from pathlib import Path
import cli_desktop_copilot as gui
from cli_desktop_controls import invoke
from desktop_fixture_sqlite import connect

with tempfile.TemporaryDirectory(prefix="dl-bridge-",dir="/private/tmp") as tmp:
    base = Path(tmp)
    root = base / "profiles"
    root.mkdir(mode=0o700)
    os.environ.update(HOME=tmp,CFFIXED_USER_HOME=tmp)
    def call(*args):
        return invoke(root,"--identity","local","--json",*args)
    call("identity-init")
    call("session-add","fixture","Q25待核对")
    calls = [dict(id=str(i), type='function', function=dict(name='read' if i < 4 else 'shell',
             arguments='{}' if i < 4 else '{"command":"fixture-no-run"}')) for i in range(5)]
    messages = [dict(role='user', content='fixture'), dict(role='assistant', tool_calls=calls)]
    messages += [dict(role='tool', tool_call_id=str(i), content='ok') for i in range(4)]
    raw = json.dumps(dict(active=True, messages=messages, pending='4', pending_operation='a'*64,
        _dunlin_run='run', _dunlin_command_dispatch=dict(version=1, proposal=1, call_id='4')))
    with connect(Path(root)/'conversations.sqlite') as sql:
        sql.execute("INSERT INTO macos_dispatch_admissions(chat,run,proposal,call_id) VALUES('fixture','run',1,'4')")
        sql.execute('UPDATE chats SET state=? WHERE id=?', (raw,'fixture'))
        sql.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES('run','fixture','fixture','{}','unknown')")
        for i, call in enumerate(calls):
            sql.execute("""INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,
                result,result_sequence,stage,outcome) VALUES('fixture','run',1,?,?,?,?,?,?,?)""",
                (call['id'],call['function']['name'],call['function']['arguments'],
                 'ok' if i<4 else None,i+2 if i<4 else None,'committed' if i<4 else 'unknown',
                 'completed' if i<4 else None))
    with gui.graphical_owner(base,root) as proc:
        def ax(*args):
            return subprocess.check_output([sys.argv[6],str(proc.pid),gui.app,root,*args],timeout=15)
        time.sleep(2)
        nodes=json.loads(ax("list"))
        if not any("fixture-no-run" in str(n) for n in nodes):
            print([(n.get("r"),n.get("id")) for n in nodes if "Q25待核对" in str(n)])
            ax("press","Q25待核对")
            time.sleep(1)
        for step in range(2):
            nodes=json.loads(ax("list"))
            counts=[sum(term in str(n) for n in nodes) for term in ("有操作可能已经发生","fixture-no-run","不要重新发送相同执行","Tool effect outcome is unknown")]
            for n in nodes:
                if any(x in str(n) for x in ["fixture","未确认","核对","unknown","执行","operation","receipt","未决"]):print(n)
            print("notice,command,guidance,placeholder",counts)
            assert counts==[1,1,1,0]
            time.sleep(1)
    with connect(root/"conversations.sqlite") as sql:
        after=json.loads(sql.execute("SELECT state FROM chats WHERE id='fixture'").fetchone()[0])
        for key in ("pending","pending_operation","messages","_dunlin_command_dispatch"):
            assert after[key]==json.loads(raw)[key]
    print("PASS single rendered notice, pending operation and messages unchanged")
