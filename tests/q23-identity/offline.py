"""完整 SDK 独立离线实测。仅使用测试临时身份和进程内回调，不启动任何账号或模型。"""
from contextlib import closing,contextmanager
from pathlib import Path
import ctypes as C
import json,os,subprocess,sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab
from lab import ROOT,WORK,HERE,OUT,private,batch,metadata,close,require,record,fingerprint,relative
sys.path.insert(0,str(ROOT/"tests"))
from desktop_fixture_sqlite import connect
SDK=os.environ.get("Q23_IDENTITY_SDK","5")
require(SDK in ("3","4","5"),"仅允许指定的完整 SDK")
LIB=ROOT/("build/q23-"+{"3":"c","4":"d","5":"e"}[SDK]+"/libdunlin-test.dylib")
READY=ROOT/("reports/q23/lead/sdk"+SDK+".ready")
P,S,I,L=C.c_void_p,C.c_char_p,C.c_int,C.c_longlong
Verify=C.CFUNCTYPE(I,P)


def wire(value):
    return json.dumps(value,ensure_ascii=False).encode()


def event(name,**data):
    print(json.dumps(dict(event=name,**data),ensure_ascii=False,sort_keys=True),flush=True)


def api():
    global lib
    lib=C.CDLL(str(LIB),mode=C.RTLD_LOCAL)
    for name,ret,args in [
        ("open",P,[S]),("close",None,[P]),("free",None,[P]),("bind_identity",I,[P,S]),
        ("workspace_request",P,[P,S]),("read_identity_view",P,[S,S,S]),("add_chat",I,[P,S,S,S]),
        ("messages",P,[P,S]),("delete_reviewed_chat",I,[P,S,I,S,I]),("delete_chat",I,[P,S]),
        ("chat_operation_begin",I,[P,S,P]),("chat_operation_end",None,[P,P]),
        ("open_agent_worker",P,[P]),("index_pending",I,[P,C.c_uint]),
        ("search_filtered",P,[P,S,S,L]),("transcript_restore",I,[P,S,S,S]),
        ("identity_open",P,[S]),("identity_close",None,[P]),("identity_request",P,[P,S]),
        ("guest_manage",P,[P,S,S,L,S,I,Verify,P]),("guest_bind",P,[P,S,L]),("guest_close",None,[P]),
        ("guest_chat",P,[P,S,S,S])]:
        fn=getattr(lib,"dc_"+name)
        fn.argtypes,fn.restype=args,ret


def take(raw):
    assert raw
    try:return json.loads(C.string_at(raw))
    finally:lib.dc_free(raw)


@contextmanager
def store(directory,identity=b"local"):
    h=lib.dc_open(os.fsencode(directory))
    assert h
    try:
        assert lib.dc_bind_identity(h,identity)
        yield h
    finally:lib.dc_close(h)


@contextmanager
def sql(directory):
    with closing(connect(directory/"conversations.sqlite")) as db,db:
        yield db


def request(h,op,**kwargs):
    data=dict(op=op,**kwargs)
    result=take(lib.dc_workspace_request(h,wire(data)))
    event("work",request=data,reply=result)
    return result


def add(h,chat):
    assert lib.dc_add_chat(h,chat.encode(),chat.encode(),b"")
    event("add",chat=chat)


def preview(h,chat):
    return request(h,"chats.cleanup.preview",id=chat,review=True)["data"]


def attempt(h,chat,stamp=None,stopped=0,keep=0):
    result=lib.dc_delete_reviewed_chat(h,chat.encode(),keep,stamp.encode() if stamp else None,stopped)
    event("delete",chat=chat,review=stamp,stopped=stopped,keep=keep,result=result)
    return result


def archive(h,chat,value=True):
    return request(h,"chats.update",id=chat,field="archived",value=value)["ok"]


def checkpoint(db,chat,**args):
    state=dict(version=2,active=False,messages=[],rounds=1)
    state.update(args)
    event("checkpoint",id=chat,state=state)
    assert db.execute("UPDATE chats SET state=? WHERE id=?",(wire(state).decode(),chat)).rowcount==1


def snapshot(db,chat):
    return db.execute("SELECT c.state,p.archived,p.draft,p.pinned,c.title FROM chats c JOIN chat_properties p "
                      "ON c.id=p.chat WHERE c.id=?",(chat,)).fetchall()


def gates(root):
    flags=dict(active=dict(active=True),pending=dict(pending="owned"),operation=dict(pending_operation="owned"),
        sealed=dict(sealed=True),parallel=dict(parallel_reads=[]),args=dict(pending_arguments=None),
        unknown=dict(status=5),bad=dict(status="0"),version=dict(version=99),null=dict(pending=None),
        broken={},grant={},issued={},lease={},revoking={},run={},running={},waiting={},cancel_requested={})
    with store(root) as h,sql(root) as db:
        for key,values in flags.items():
            add(h,key)
            checkpoint(db,key,**values)
            if key=="broken":db.execute("UPDATE chats SET state='bad' WHERE id=?",(key,))
            if key=="run":db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES('run','run','test','{}')")
            if key in ("grant","issued"):
                db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES(?,'none','{}','test',?)",
                           (key,"awaiting" if key=="grant" else "issued_once"))
            if key in ("lease","revoking"):
                db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state) "
                           "VALUES(?,'local',?,'test','demo','test',1,99999999999,?)",(key,key,"active" if key=="lease" else key))
            if key in ("running","waiting","cancel_requested"):
                db.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state)"
                           " VALUES(?,'',?,'','','',0,0,'test',?)",(key,key,key))
            db.commit()
            initial=snapshot(db,key)
            assert not archive(h,key)
            view=preview(h,key)
            assert not view["canDelete"] and not view["stoppedSchedule"]
            assert not attempt(h,key) and not attempt(h,key,view["review"],1)
            assert initial==snapshot(db,key) and initial[0][1]==0
        for code in (0,1,2,3,4,7):
            key="ok"+str(code)
            add(h,key)
            checkpoint(db,key,status=code)
            db.commit()
            assert archive(h,key) and archive(h,key,False)
            assert attempt(h,key,preview(h,key)["review"])
        event("boundary",blocked=list(flags),acceptedStatuses=[0,1,2,3,4,7])
        assert len(db.execute("SELECT id FROM chats").fetchall())==len(flags)


class Operation(C.Structure):
    _fields_=[("chat",S),("next",P)]


@contextmanager
def claimed(h,key):
    worker=lib.dc_open_agent_worker(h)
    assert worker
    claim=Operation()
    label=key.encode()
    try:
        assert lib.dc_chat_operation_begin(worker,label,C.byref(claim))
        try:yield
        finally:lib.dc_chat_operation_end(worker,C.byref(claim))
    finally:lib.dc_close(worker)


def changes(root):
    with store(root) as h,sql(root) as db:
        for key in ["free","protected","silent","abort","later","held","draft","reused","archived","queued"]:
            add(h,key)
        with claimed(h,"held"):
            assert not archive(h,"held") and not attempt(h,"held") and not lib.dc_delete_chat(h,b"held")
        assert archive(h,"held") and attempt(h,"held")
        assert archive(h,"archived")
        checkpoint(db,"archived",pending_operation="owned")
        db.commit()
        assert not preview(h,"archived")["canDelete"] and not attempt(h,"archived")
        assert archive(h,"archived",False) and not archive(h,"archived")
        for value in ["abcd","wxyz"]:
            assert request(h,"chats.update",id="draft",field="draft",value=value)["ok"]
            if value=="abcd":old=preview(h,"draft")
        assert old["exclusiveBytes"]==preview(h,"draft")["exclusiveBytes"]
        assert not attempt(h,"draft",old["review"])
        assert snapshot(db,"draft")[0][2]=="wxyz"
        old=preview(h,"reused")
        assert attempt(h,"reused",old["review"])
        add(h,"reused")
        assert not attempt(h,"reused",old["review"])
        db.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state)"
                   " VALUES('q','','queued','','','',0,0,'test','queued')")
        for chat,raise_sql in [("silent","IGNORE"),("abort","ABORT,'owned'")]:
            db.execute(f"CREATE TRIGGER stop_{chat} BEFORE DELETE ON chats WHEN OLD.id='{chat}' "
                       f"BEGIN SELECT RAISE({raise_sql}); END")
        db.commit()
        plan={}
        for key in ("free","silent","abort","protected","queued"):
            review=preview(h,key)
            assert review["canDelete"]
            readonly=take(lib.dc_read_identity_view(os.fsencode(root),b"local",wire(dict(op="chats.cleanup.preview",id=key,review=True))))
            assert readonly["data"]==review,readonly
            plan[key]=review["review"]
        checkpoint(db,"protected",active=True)
        db.commit()
        dropped=[key for key,stamp in plan.items() if attempt(h,key,stamp)]
        assert dropped==["free","queued"]
        assert not db.execute("SELECT chat FROM agent_jobs").fetchall()
        assert not db.execute("SELECT chat FROM index_deletions WHERE chat IN('silent','abort')").fetchall()
    with store(root),sql(root) as db:
        kept=sorted(r[0] for r in db.execute("SELECT id FROM chats"))
        assert kept==["abort","archived","draft","later","protected","reused","silent"]
        assert all(snapshot(db,k) for k in kept)
        event("restart",deleted=dropped,kept=kept)


def schedule_fixture(db,key,receipt=5,other=None):
    stamp=1797754777000
    marker=dict(kind="schedule",occurrences=[dict(id=key,revision=1,scheduledAtMs=stamp)])
    message=dict(role="user",content="本地定时输入",_dunlin_schedule=marker)
    checkpoint(db,key,active=True,_dunlin_run=key,messages=[message])
    db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES(?,?,'test','{}')",(key,key))
    db.execute("INSERT INTO session_schedule_receipts(identity,session,id,revision,occurrence_ms,run,source_sequence,decision_ms,state)"
               " VALUES('local',?,?,1,?,?,0,?,?)",(key,key,stamp,other or key,stamp,receipt))
    event("receipt",state=receipt,id=key,run=other or key)
    db.commit()


def schedules(root):
    with store(root) as h,sql(root) as db:
        for state in range(1,7):
            key="receipt"+str(state)
            add(h,key)
            schedule_fixture(db,key,state)
            view=preview(h,key)
            assert not view["canDelete"] and not archive(h,key)
            assert not attempt(h,key) and not attempt(h,key,view["review"],0)
            eligible=state in (3,4,5)
            assert view["stoppedSchedule"]==eligible
            assert not attempt(h,key,None,1) and not attempt(h,key,"f"*64,1)
            if eligible:
                with claimed(h,key):
                    assert not attempt(h,key,view["review"],1) and not lib.dc_delete_chat(h,key.encode())
            assert bool(attempt(h,key,view["review"],1))==eligible
            assert bool(snapshot(db,key))!=eligible
            assert bool(db.execute("SELECT id FROM session_schedule_receipts WHERE session=?",(key,)).fetchall())!=eligible
        for key in ("different","two","raw"):
            add(h,key)
            schedule_fixture(db,key,5,"foreign" if key=="different" else None)
            if key=="two":
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES('two2','two','test','{}')")
                db.commit()
            if key=="raw":
                assert lib.dc_delete_chat(h,b"raw")
                continue
            view=preview(h,key)
            assert not view["canDelete"] and not view["stoppedSchedule"] and not attempt(h,key,view["review"],1)
    with store(root) as h,sql(root) as db:
        key="receipt1"
        assert db.execute("SELECT state FROM session_schedule_receipts WHERE session=?",(key,)).fetchone()==(5,)
        view=preview(h,key)
        assert view["stoppedSchedule"] and attempt(h,key,view["review"],1)
        assert not snapshot(db,key)
        event("coldRecovery",was="running",now="interrupted",confirmed=key)


def search(root):
    with store(root) as h,sql(root) as db:
        body=dict(title="记录",messages=[dict(role="user",content="记录 snowfalcon"),dict(role="assistant",content="回答")])
        for key in ("origin","other"):
            assert lib.dc_transcript_restore(h,key.encode(),b"local",wire(body))
        event("restore",body=body)
        assert lib.dc_index_pending(h,100)==0
        def hits():
            rows=take(lib.dc_search_filtered(h,b"snowfalcon",None,0))
            event("hits",rows=rows)
            return {r["chat"] for r in rows}
        assert hits()=={"origin","other"}
        state=json.loads(snapshot(db,"other")[0][0])
        state["messages"][0]["_dunlin_reference"]=dict(source="synthetic23")
        db.execute("UPDATE chats SET state=? WHERE id='other'",(wire(state).decode(),))
        db.commit()
        assert hits()=={"origin"}
        rows=take(lib.dc_messages(h,b"other"))
        assert rows[0]["role"]=="reference"
        assert not request(h,"index.source",chat="other",sequence=0,text="记录 snowfalcon")["ok"]
        assert request(h,"index.source",chat="origin",sequence=0,text="记录 snowfalcon")["ok"]
        adjacent=request(h,"index.source",chat="other",sequence=1,text="回答")
        assert adjacent["ok"] and "snowfalcon" not in str(adjacent)
        assert not db.execute("SELECT id FROM run_records").fetchall()


def guests(root):
    # 宿主参数只对本次临时目录中的合成目录对象有效，绝不调用系统认证或发送消息。
    assert root==Path.cwd()/"identity" and root.resolve()==root and root.parent.parent==WORK
    assert os.environ["HOME"]==str(root.parent/"HOME")
    catalog=lib.dc_identity_open(os.fsencode(root))
    assert catalog
    def identity(op,**kw):
        reply=take(lib.dc_identity_request(catalog,wire(dict(op=op,**kw))))
        event("identity",op=op,request=kw,result=reply)
        return reply
    def modify(op,row=None,name="",confirm=0,allowed=True,success=True):
        row=row or dict(id="",guestRevision=0)
        checks=[]
        @Verify
        def fixture(context):
            checks.append(context==catalog)
            return int(context==catalog and allowed)
        reply=take(lib.dc_guest_manage(catalog,op.encode(),row["id"].encode(),row["guestRevision"],
                                       name.encode(),confirm,fixture,catalog))
        event("guestProfile",op=op,id=row["id"],nickname=name,revision=row["guestRevision"],
              confirmed=confirm,localFixture=allowed,checks=checks,result=reply)
        assert checks==([] if op=="promote" and not confirm else [True])
        assert reply["ok"]==success
        if not success:assert reply["error"]=="guest_change_denied"
        return reply.get("data")
    def bind(row):
        session=lib.dc_guest_bind(catalog,row["id"].encode(),row["guestRevision"])
        assert session
        return session
    def history(session):
        return take(lib.dc_guest_chat(session,wire(dict(op="history")),None,None))
    def unique(rows,ident):
        entry,=[r for r in rows if r["id"]==ident]
        return entry
    def populate(row,session,label):
        assert history(session)==[]
        directory=Path(row["directory"])
        assert directory==root/"Identities"/row["id"]
        assert not lib.dc_open(os.fsencode(directory))
        assert not lib.dc_read_identity_view(os.fsencode(directory),row["id"].encode(),wire(dict(op="chats.list")))
        body=[dict(role="user",content=label),dict(role="assistant",content=label+"答复")]
        state=dict(version=1,active=False,rounds=0,messages=[body[0],dict(role="system",content="隐藏帧"),body[1]])
        with sql(directory) as db:
            db.execute("INSERT INTO chats(id,title,workspace,state) VALUES('guest-chat','访客对话','',?)",(wire(state).decode(),))
        result=history(session)
        event("guestHistory",id=row["id"],fixture=state,visible=result)
        assert result==body
        ops=["command","workspace","file","mcp","plugin","iot","shared","promote","knowledge","history","send"]
        for op in ops:
            invalid=wire(dict(op=op,role="admin",id="local",text="forbidden",path=str(root/"unexpected")))
            assert not lib.dc_guest_chat(session,invalid,None,None)
        assert not lib.dc_guest_chat(session,wire(dict(op="send",text="无模型配置拒绝")),None,None)
        assert not (root/"unexpected").exists() and history(session)==body
        with sql(directory) as db:assert not db.execute("SELECT id FROM run_records").fetchall()
        event("guestRejected",operations=ops,sendWithoutModel=True,ordinaryOwner=False,ordinaryRead=False,runs=0)
    a=b=None
    try:
        before=identity("list")["data"]
        modify("create",allowed=False,success=False)
        assert before==identity("list")["data"]
        initial,=[r for r in modify("create") if r["kind"]=="guest"]
        assert initial["name"]=="" and initial["guestRevision"]==1
        a=bind(initial)
        modify("rename",initial,"同名访客",allowed=False,success=False)
        renamed=unique(modify("rename",initial,"同名访客"),initial["id"])
        assert renamed["guestRevision"]==2 and renamed["name"]=="同名访客"
        assert not lib.dc_guest_chat(a,b'{"op":"history"}',None,None)
        lib.dc_guest_close(a)
        a=bind(renamed)
        modify("rename",initial,"过期",success=False)
        modify("promote",initial,"过期",1,success=False)
        second,=[r for r in modify("create",name="同名访客") if r["kind"]=="guest" and r["id"]!=renamed["id"]]
        b=bind(second)
        assert second["directory"]!=renamed["directory"] and second["name"]==renamed["name"]
        for row,session,label in [(renamed,a,"甲访客"),(second,b,"乙访客")]:
            assert identity("select",id=row["id"],epoch=1)["error"]=="guest_requires_host"
            populate(row,session,label)
        modify("promote",renamed,"离线身份",success=False)
        modify("promote",renamed,"离线身份",1,allowed=False,success=False)
        modify("promote",renamed,before[0]["name"],1,success=False)
        with closing(connect(root/"identities.sqlite")) as db:
            db.execute("CREATE TRIGGER rollback_guest BEFORE DELETE ON guest_profiles BEGIN SELECT RAISE(ABORT,'owned'); END")
            db.commit()
            modify("promote",renamed,"离线身份",1,success=False)
            assert unique(identity("list")["data"],renamed["id"])==renamed
            db.execute("DROP TRIGGER rollback_guest")
            db.commit()
        person=unique(modify("promote",renamed,"离线身份",1),renamed["id"])
        assert person["kind"]=="person" and person["directory"]==renamed["directory"]
        assert not lib.dc_guest_chat(a,b'{"op":"history"}',None,None)
        assert not lib.dc_guest_bind(catalog,renamed["id"].encode(),renamed["guestRevision"])
        assert history(b)[0]["content"]=="乙访客"
        modify("promote",renamed,"重放",1,success=False)
    finally:
        if a:lib.dc_guest_close(a)
        if b:lib.dc_guest_close(b)
        lib.dc_identity_close(catalog)
    catalog=lib.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        rows=identity("list")["data"]
        assert unique(rows,person["id"])==person and unique(rows,second["id"])==second
        assert all(r in rows for r in before)
        with store(Path(person["directory"]),person["id"].encode()) as h:
            messages=take(lib.dc_messages(h,b"guest-chat"))
            assert "甲访客" in str(messages) and "乙访客" not in str(messages)
            event("promotedReadback",id=person["id"],messages=messages,unmodified=len(before))
    finally:lib.dc_identity_close(catalog)
    return person,second


def main(tag,*names):
    out=batch(tag)
    lab.TARGETS=[LIB,READY]
    inputs=[Path(__file__),ROOT/"tests/desktop_fixture_sqlite.py",ROOT/"include/dunlin/desktop.h",ROOT/"desktop/chat_cleanup_macos.inc"]
    log=metadata(inputs)
    log["scenarios"]=[]
    record(out/"offline.py",Path(__file__).read_text())
    try:
        for name in names:
            with private(name) as (wd,env):
                env["Q23_IDENTITY_SDK"]=SDK
                argv=[sys.executable,"-IBu",str(Path(__file__).resolve()),"--child",name]
                path=out/(name+".log")
                with path.open("xb") as stream:
                    p=subprocess.run(argv,cwd=wd,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=45)
                good=not p.returncode and path.read_bytes().endswith(("PASS "+name+"\n").encode())
                log["scenarios"].append(dict(name=name,argv=argv,exit=p.returncode,passed=good,
                    path=relative(path),sha256=fingerprint(path)))
                print(name,p.returncode,"PASS" if good else path.read_text()[-750:],flush=True)
    finally:close(out,log)
    require(names and all(t["passed"] for t in log["scenarios"]),"有场景未通过")


if __name__=="__main__":
    require(READY.is_file() and fingerprint(LIB) in READY.read_text(),"仅使用主线已标记的完整 SDK")
    if sys.argv[1]=="--child":
        base=Path.cwd()
        require(base.parent==WORK and base==base.resolve() and os.environ["HOME"]==str(base/"HOME") and
                os.environ["CFFIXED_USER_HOME"]==os.environ["HOME"] and sys.platform=="darwin" and
                sys.flags.optimize==0,"仅在离线私有目录中运行")
        api()
        root=base/"identity"
        root.mkdir(mode=0o700)
        name=sys.argv[2]
        {"gates":gates,"changes":changes,"schedules":schedules,"search":search,"guests":guests}[name](root)
        print("PASS",name)
    else:main(*sys.argv[1:])
