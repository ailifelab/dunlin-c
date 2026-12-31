"""已停调度的专属验收。只在临时身份中使用伪终端，禁止模型、网络和系统认证。"""
from pathlib import Path
import ctypes as C
import json,os,pty,re,select,subprocess,sys
from contextlib import contextmanager
sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab,offline
from lab import ROOT,WORK,OUT,HERE,CLI,private,batch,close,record,metadata,fingerprint,require,relative
from offline import LIB,READY,event,wire,store,sql,add,checkpoint,schedule_fixture,take,P,S,I
CMD="session-delete-stopped"
KEEP="keep-memories"
DROP="delete-memories"


def args(*words,identity="local"):
    return [str(cli),"--desktop-data",str(root),"--json","--identity",identity,*words]


def invoke(*words,rc=0,identity="local",stdin=b""):
    argv=args(*words,identity=identity)
    p=subprocess.run(argv,input=stdin,capture_output=True,timeout=15)
    event("cli",argv=argv,exit=p.returncode,stdout=p.stdout.decode(),stderr=p.stderr.decode())
    assert p.returncode==rc and b"private-" not in p.stdout and os.fsencode(root) not in p.stdout
    return json.loads(p.stdout) if p.stdout else {}


def terminal(chat,policy,stamp,answers,rc,during=None):
    argv=args(CMD,chat,policy,"confirm",stamp)
    master,slave=pty.openpty()
    try:
        with subprocess.Popen(argv,stdin=slave,stderr=slave,stdout=subprocess.PIPE) as child:
            display=b""
            try:
                for index,response in enumerate(answers,1):
                    while display.count(b"[y/N]")<index:
                        ready=select.select([master,child.stdout],[],[],8)[0]
                        assert master in ready,(ready,child.poll(),display)
                        display+=os.read(master,4096)
                    assert chat.encode() in display and b"local" in display and b"private-" not in display
                    if index==2:
                        assert b"Permanently delete" in display
                        if during:during()
                    os.write(master,response.encode()+b"\n")
                out,_=child.communicate(timeout=10)
                event("pty",argv=argv,exit=child.returncode,answers=answers,display=display.decode(),out=out.decode())
                assert child.returncode==rc and b"private-" not in out and os.fsencode(root) not in out
                return json.loads(out)
            finally:
                if child.poll() is None:child.terminate()
    finally:
        os.close(master)
        os.close(slave)


def setup(*names):
    root.mkdir(mode=0o700)
    assert invoke("identity-init")["epoch"]==1
    with store(root) as h:
        for key in names:
            add(h,key)
            if key=="archived":assert offline.archive(h,key)
        add(h,"unrelated")
    with store(root),sql(root) as db:
        for key in names:schedule_fixture(db,key)
    changes=root/"changes"
    changes.mkdir(exist_ok=True)
    for key in [*names,"unrelated"]:(changes/(key+".json")).write_bytes(b"owned")
    (root.parent/"retained.txt").write_bytes(b"owned")


def unchanged(*names):
    with store(root),sql(root) as db:
        visible={r[0] for r in db.execute("SELECT id FROM chats")}
        assert visible==set(names)|{"unrelated"},visible
        assert set(p.stem for p in (root/"changes").glob("*.json"))==visible
        assert (root.parent/"retained.txt").read_bytes()==b"owned"
        event("retained",visible=sorted(visible),runs=db.execute("SELECT id,finished FROM run_records ORDER BY id").fetchall())


def preview(chat,policy=DROP):
    view=invoke(CMD,chat,policy,"preview")
    assert view["chat"]==chat and view["memories"]==policy and view["command"]==CMD
    assert view["stoppedSchedule"] is True and view["cleanup"]["messages"]==1
    assert re.fullmatch("[0-9a-f]{64}",view["digest"])
    return view["digest"]


def basic():
    setup("tick")
    invoke("session-delete","tick",DROP,"preview",rc=1)
    assert invoke("session-delete-batch","preview")["protected"]==1
    digest=preview("tick")
    helptext=subprocess.run([str(cli),"--help"],stdin=subprocess.DEVNULL,capture_output=True,timeout=12)
    line=next((s for s in (helptext.stdout+helptext.stderr).decode().splitlines() if CMD in s),"")
    assert CMD+" CHAT keep-memories|delete-memories REVIEW" in line
    event("help",line=line)
    unchanged("tick")
    invoke(CMD,"tick",DROP,"confirm",digest,rc=64,stdin=b"yes\nyes\n")
    for answers in [["no"],["yes","no"]]:
        terminal("tick",DROP,digest,answers,1)
        unchanged("tick")
    result=terminal("tick",DROP,digest,["yes","yes"],0)
    assert result["deleted"] and result["chat"]=="tick" and result["memories"]==DROP and result["stoppedSchedule"]
    unchanged()
    assert [r["id"] for r in invoke("sessions")["chats"]]==["unrelated"]
    with store(root),sql(root) as db:
        for table in ["run_records","session_schedule_receipts","session_schedules"]:
            assert not db.execute("SELECT * FROM "+table).fetchall()
    invoke(CMD,"tick",DROP,"preview",rc=1)


def invalid():
    setup("tick")
    digest=preview("tick")
    for words in [[],["tick"],["tick",DROP],["tick","wrong","preview"],["tick",DROP,"yes"],
                  ["tick",DROP,"confirm","bad"],["tick",DROP,"confirm",digest,"other"],
                  ["tick","other",DROP,"preview"],["../tick",KEEP,"preview"]]:
        invoke(CMD,*words,rc=64)
    invoke("--stdin",CMD,"tick",DROP,"preview",rc=64)
    invoke("--revision","1",CMD,"tick",DROP,"preview",rc=64)
    invoke(CMD,"tick",DROP,"preview",identity="not-local",rc=69)
    invoke(CMD,"unrelated",DROP,"preview",rc=1)
    invoke(CMD,"missing",DROP,"preview",rc=1)
    for policy,stamp in [(KEEP,digest),(DROP,"f"*64)]:
        terminal("tick",policy,stamp,[],69)
    master,slave=pty.openpty()
    other,display=pty.openpty()
    try:
        p=subprocess.run(args(CMD,"tick",DROP,"confirm",digest),stdin=slave,stderr=display,
                         stdout=subprocess.PIPE,timeout=8)
        event("splitTTY",exit=p.returncode,out=p.stdout.decode())
        assert p.returncode==64
    finally:
        for fd in (master,slave,other,display):os.close(fd)
    unchanged("tick")
    assert digest==preview("tick")


def pending():
    setup("tick")
    with store(root) as h,sql(root) as db:
        before=json.loads(offline.snapshot(db,"tick")[0][0])
        def refused(why):
            db.commit()
            event("refuse",reason=why)
            invoke(CMD,"tick",DROP,"preview",rc=1)
            assert offline.snapshot(db,"tick")
        for key,value in [("pending","pending"),("pending_operation","owned"),("pending_arguments",None),
                          ("sealed",True),("parallel_reads",[]),("status",5),("_dunlin_run","different")]:
            checkpoint(db,"tick",**dict(before,**{key:value}))
            refused(key)
        checkpoint(db,"tick",**before)
        for key,value in [("state",1),("state",2),("state",6),("source_sequence",1),("revision",2),("run","another")]:
            current=db.execute(f"SELECT {key} FROM session_schedule_receipts").fetchone()[0]
            db.execute(f"UPDATE session_schedule_receipts SET {key}=?",(value,))
            refused([key,value])
            assert db.execute(f"SELECT {key} FROM session_schedule_receipts").fetchone()[0]==value
            db.execute(f"UPDATE session_schedule_receipts SET {key}=?",(current,))
        db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES('other','tick','test','{}')")
        refused("secondRun")
        db.execute("DELETE FROM run_records WHERE id='other'")
        for state in ["running","waiting","cancel_requested"]:
            db.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state) "
                       "VALUES(?,'','tick','','','',0,0,'test',?)",("job-"+state,state))
            refused(state)
            db.execute("DELETE FROM agent_jobs WHERE id=?",("job-"+state,))
        for key in ["tick","unrelated"]:
            for state in ["awaiting","issued_once"]:
                db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES(?,'none','{}','test',?)",
                           (key,state))
                refused([key,state])
                assert db.execute("SELECT status FROM grant_records").fetchall()==[(state,)]
                db.execute("DELETE FROM grant_records")
            for state in ["active","revoking"]:
                db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state)"
                           " VALUES('lease','local',?,'test','test','test',1,99999999999,?)",(key,state))
                refused([key,state])
                assert db.execute("SELECT state FROM capability_leases").fetchall()==[(state,)]
                db.execute("DELETE FROM capability_leases")
        db.commit()
        with offline.claimed(h,"tick"):
            digest=preview("tick")
            terminal("tick",DROP,digest,["yes","yes"],69)
            assert offline.snapshot(db,"tick")
    unchanged("tick")


def revisions():
    setup("tick")
    def mutate(query):
        with store(root),sql(root) as db:
            assert db.execute(query).rowcount==1
            event("during",query=query)
    for query in ["UPDATE session_schedule_receipts SET state=4 WHERE session='tick'",
                  "UPDATE session_schedule_receipts SET decision_ms=decision_ms+1 WHERE session='tick'",
                  "UPDATE chat_workspace_bindings SET revision=revision+1 WHERE chat='tick'",
                  "UPDATE chat_properties SET draft='private-1' WHERE chat='tick'",
                  "UPDATE chat_properties SET draft='private-2' WHERE chat='tick'",
                  "UPDATE chat_properties SET pinned=1 WHERE chat='tick'"]:
        digest=preview("tick")
        terminal("tick",DROP,digest,["yes","yes"],69,lambda:mutate(query))
        unchanged("tick")
        assert preview("tick")!=digest
    digest=preview("tick")
    with store(root),sql(root) as db:
        db.execute("CREATE TRIGGER keep_source BEFORE DELETE ON chats WHEN OLD.id='tick' BEGIN SELECT RAISE(IGNORE); END")
    terminal("tick",DROP,digest,["yes","yes"],1)
    unchanged("tick")
    assert digest==preview("tick")


def identity():
    setup("tick")
    digest=preview("tick")
    def change():
        catalog=offline.lib.dc_identity_open(os.fsencode(root))
        assert catalog
        try:
            for data in (dict(op="create",id="other",kind="person",name="另一个人",members=[]),
                         dict(op="select",id="other",epoch=1)):
                reply=take(offline.lib.dc_identity_request(catalog,wire(data)))
                event("identity",request=data,reply=reply)
                assert reply["ok"]
        finally:offline.lib.dc_identity_close(catalog)
    terminal("tick",DROP,digest,["yes","yes"],69,change)
    unchanged("tick")
    assert invoke("identity-current",identity="other")["epoch"]==2
    assert not (root/"Identities"/"other"/"conversations.sqlite").exists()


def memories():
    setup("keep","drop")
    fn=offline.lib.dc_identity_knowledge_call
    fn.argtypes,fn.restype=[P,S,S],P
    def knowledge(h,op,**args):
        payload=dict(op=op,scope="global",scopeID="",**args)
        reply=take(fn(h,b"local",wire(payload)))
        event("memory",request=payload,result=reply)
        assert reply["ok"]
        return reply["data"]
    with store(root) as h:
        for key in ["keep","drop"]:
            source=take(offline.lib.dc_messages(h,key.encode()))[0]
            knowledge(h,"memory.create",id="mem-"+key,subject="local",kind="preference",sourceChat=key,
                      sourceSequence=0,sourceHash=source["sourceHash"],text="private-"+key)
        knowledge(h,"memory.create",id="independent",subject="local",kind="preference",text="private-independent")
        assert len(knowledge(h,"memory.list")["rows"])==3
    for chat,policy in [("keep",KEEP),("drop",DROP)]:
        digest=preview(chat,policy)
        result=terminal(chat,policy,digest,["yes","yes"],0)
        assert result["memories"]==policy and result["cacheCleared"] and result["deleted"]
    unchanged()
    with store(root) as h:
        rows={r["id"]:r for r in knowledge(h,"memory.list")["rows"]}
        assert set(rows)=={"mem-keep","independent"} and rows["mem-keep"]["independent"]


def combined():
    setup("tick")
    with store(root),sql(root) as db:
        state=json.loads(offline.snapshot(db,"tick")[0][0])
        marker=state["messages"][0]["_dunlin_schedule"]["occurrences"]
        marker.append(dict(id="second",revision=1,scheduledAtMs=1797754776999))
        checkpoint(db,"tick",**state)
        db.execute("INSERT INTO session_schedule_receipts VALUES('local','tick','second',1,1797754776999,'tick',0,1797754777000,5)")
        db.commit()
        digest=preview("tick")
        marker[1]=marker[0]
        checkpoint(db,"tick",**state)
        db.commit()
        invoke(CMD,"tick",DROP,"preview",rc=1)
        marker[1]=dict(id="second",revision=1,scheduledAtMs=1797754776999)
        checkpoint(db,"tick",**state)
        db.execute("UPDATE session_schedule_receipts SET state=3 WHERE id='second'")
        db.commit()
        invoke(CMD,"tick",DROP,"preview",rc=1)
        db.execute("UPDATE session_schedule_receipts SET state=5 WHERE id='second'")
    assert digest==preview("tick")
    assert terminal("tick",DROP,digest,["yes","yes"],0)["deleted"]
    unchanged()


def archived():
    setup("archived")
    assert invoke("session","archived")["session"]["archived"]
    invoke("session-delete","archived",KEEP,"preview",rc=1)
    plan=invoke("session-delete-batch","preview")
    assert plan["protected"]==1 and plan["eligible"]==1 and plan["archived"]==1
    digest=preview("archived")
    assert terminal("archived",DROP,digest,["yes","yes"],0)["deleted"]
    unchanged()


def explicit():
    setup("archived")
    assert invoke("session","archived")["session"]["archived"]
    invoke("session-delete","archived",KEEP,"preview",rc=1)
    assert invoke("session-delete-batch","preview")["protected"]==1
    result=invoke(CMD,"archived",DROP,"preview",rc=1)
    assert "session-unarchive" in str(result)
    assert invoke("session","archived")["session"]["archived"]
    unchanged("archived")
    assert not invoke("session-unarchive","archived")["archived"]
    digest=preview("archived")
    assert terminal("archived",DROP,digest,["yes","yes"],0)["deleted"]
    unchanged()


def outcomes():
    setup("failed","stopped","interrupted")
    with store(root),sql(root) as db:
        for key,state in [("failed",3),("stopped",4),("interrupted",5)]:
            db.execute("UPDATE session_schedule_receipts SET state=? WHERE session=?",(state,key))
    for key in ["failed","stopped","interrupted"]:
        info=invoke(CMD,key,KEEP,"preview")
        assert info["state"]==key and info["stoppedSchedule"] and info["sourceSequence"]==0
        assert terminal(key,KEEP,info["digest"],["yes","yes"],0)["deleted"]
    unchanged()


def newpending():
    from archive_probe import readonly
    setup("tick")
    digest=preview("tick")
    def insert():
        with store(root),sql(root) as db:
            db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES('tick','none','{}','test','issued_once')")
    terminal("tick",DROP,digest,["yes","yes"],69,insert)
    with readonly(root) as db:
        assert db.execute("SELECT status FROM grant_records").fetchall()==[("issued_once",)]
        assert db.execute("SELECT state FROM session_schedule_receipts WHERE session='tick'").fetchone()==(5,)
        assert db.execute("SELECT id FROM chats ORDER BY id").fetchall()==[("tick",),("unrelated",)]
        assert (root/"changes"/"tick.json").read_bytes()==b"owned"
        event("refusedBeforeWriter",grant="issued_once",receipt=5,chat="tick")


def onecase(name):
    # 单独运行原套件各组，用于发现首个断言后仍存在的回归。
    argv=[sys.executable,"-Bu",str(ROOT/"tests/cli_desktop_workspace.py"),str(cli),str(LIB),name]
    event("suite",argv=argv)
    p=subprocess.run(argv,capture_output=True,timeout=90)
    sys.stdout.buffer.write(p.stdout)
    sys.stdout.buffer.write(p.stderr)
    assert p.returncode==0 and b"PASS" in p.stdout


def regression():
    # 仅原有离线场景；参数完整保留，不复制或重写断言。
    for script,names in [("workspace_plus",["ws_session_removal","ws_delete_batch","ws_invalid",
                                           "ws_pending","ws_concurrency","ws_identities"]),
                         ("workspace",["edits","retained","invalid","leases","identities","atomic"])]:
        argv=[sys.executable,"-Bu",str(ROOT/"tests"/("cli_desktop_"+script+".py")),str(cli),str(LIB),*names]
        event("suite",argv=argv)
        p=subprocess.run(argv,capture_output=True,timeout=100)
        sys.stdout.buffer.write(p.stdout)
        sys.stdout.buffer.write(p.stderr)
        assert p.returncode==0 and p.stdout.count(b"PASS")==len(names)


def pendingarchive():
    import archive_probe
    def init():
        root.mkdir(mode=0o700)
        assert invoke("identity-init")["epoch"]==1
    @contextmanager
    def database():
        with store(root),sql(root) as db:yield db
    def command(directory,words):
        assert directory==root
        return args(*words)
    def execute(*words,code=0):
        return invoke(*words,rc=code)
    archive_probe.pendingarchive(root,init,execute,database,command,event)


def preserved():
    from archive_probe import readonly
    root.mkdir(mode=0o700)
    assert invoke("identity-init")["epoch"]==1
    for chat in ["target","grant","one","lease","revoking"]:
        invoke("session-add",chat,chat)
    with store(root) as h,sql(root) as db:
        for chat,state in [("grant","awaiting"),("one","issued_once")]:
            db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES(?,'none','{}','test',?)",(chat,state))
        for chat,state in [("lease","active"),("revoking","revoking")]:
            db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state) "
                       "VALUES(?,'local',?,'test','test','test',1,99999999999,?)",(chat,chat,state))
        db.commit()
        invoke("session-archive","target",rc=69)
    def state():
        with readonly(root) as db:
            grants=db.execute("SELECT * FROM grant_records ORDER BY id").fetchall()
            leases=db.execute("SELECT * FROM capability_leases ORDER BY id").fetchall()
            flags=db.execute("SELECT c.id,c.title,p.archived,p.pinned FROM chats c JOIN chat_properties p ON p.chat=c.id ORDER BY c.id").fetchall()
            event("observed",grants=grants,leases=leases,flags=flags)
            return grants,leases,flags
    grants,leases,initial=state()
    assert len(grants)==2 and len(leases)==2
    for chat in ["grant","one","lease","revoking"]:
        invoke("session-archive",chat,rc=1)
        assert state()==(grants,leases,initial)
    invoke("session-archive","target",identity="wrong",rc=69)
    assert state()==(grants,leases,initial)
    for command,verb,title,archived,pinned in [
        ("session-archive",[], "target",1,0),("session-archive",[],"target",1,0),
        ("session-pin",[],"target",1,1),("session-rename",["新标题"],"新标题",1,1),
        ("session-unarchive",[],"新标题",0,1),("session-unpin",[],"新标题",0,0)]:
        invoke(command,"target",*verb)
        got=state()
        assert got[:2]==(grants,leases)
        assert got[2]==[("target",title,archived,pinned) if row[0]=="target" else row for row in initial]
    event("preserved",active=True,revoking=True,awaiting=True,issued_once=True,allColumnsEqual=True)


def run(tag,build,*names):
    require(fingerprint(LIB) in READY.read_text(),"指定 SDK 尚未就绪")
    out=batch(tag)
    if build in ("mac2","mac3"):
        require(offline.SDK=={"mac2":"3","mac3":"5"}[build],"原包与 SDK 批次不符")
        target=CLI
        compiled=ROOT/("reports/q23/lead/"+build+".ready")
        require(fingerprint(target) in compiled.read_text(),"原包已改变")
    else:
        require(re.fullmatch("[a-z0-9]+",build),"无效批次")
        compiled=OUT/build/"run.json"
        info=json.loads(compiled.read_text())
        target=WORK/build/"dunlin"
        require(info["stable"] and info["exit"]==0 and fingerprint(target)==info["cli"],"私有命令已改变")
        require(info["inputs"].get(relative(LIB))==fingerprint(LIB),"私有命令和 SDK 必须同一批次")
    lab.TARGETS=[target,compiled,LIB,READY]
    log=metadata([HERE/"offline.py",HERE/"archive_probe.py",Path(__file__),ROOT/"tests/desktop_fixture_sqlite.py",
                  *[ROOT/"tests"/("cli_desktop_"+x+".py") for x in ("workspace","workspace_plus","controls")]])
    log["tests"]=[]
    record(out/"stopcli.py",Path(__file__).read_text())
    record(out/"archive_probe.py",(HERE/"archive_probe.py").read_text())
    try:
        for name in names:
            with private(name) as (wd,env):
                env["Q23_IDENTITY_SDK"]=offline.SDK
                argv=[sys.executable,"-IBu",str(Path(__file__).resolve()),"--child",str(target),name]
                path=out/(name+".log")
                with path.open("xb") as stream:
                    p=subprocess.run(argv,cwd=wd,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=120)
                good=not p.returncode and path.read_bytes().endswith(("PASS "+name+"\n").encode())
                log["tests"].append(dict(argv=argv,name=name,exit=p.returncode,passed=good,sha256=fingerprint(path)))
                print(name,p.returncode,"PASS" if good else path.read_text()[-680:],flush=True)
    finally:close(out,log)
    require(names and all(t["passed"] for t in log["tests"]),"存在不通过场景")


if __name__=="__main__":
    if sys.argv[1]=="--child":
        base=Path.cwd()
        root=base/"identity"
        cli=Path(sys.argv[2])
        assert base.parent==WORK and base.resolve()==base and sys.platform=="darwin" and sys.flags.optimize==0
        assert os.environ["HOME"]==os.environ["CFFIXED_USER_HOME"]==str(base/"HOME")
        assert cli==CLI or (cli==cli.resolve() and cli.parent.parent==WORK and cli.name=="dunlin")
        offline.api()
        name=sys.argv[3]
        if name in ["edits","retained","invalidws","leases","identities","atomic"]:
            onecase("invalid" if name=="invalidws" else name)
        else:
            {"basic":basic,"invalid":invalid,"pending":pending,"revisions":revisions,"memories":memories,
             "identity":identity,"combined":combined,"archived":archived,"explicit":explicit,"regression":regression,
             "pendingarchive":pendingarchive,"preserved":preserved,"outcomes":outcomes,"newpending":newpending}[name]()
        print("PASS",name)
    else:run(*sys.argv[1:])
