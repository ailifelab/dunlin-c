"""同一份旧索引先读旧版本再读新版本，验证可见性不依赖重建。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from suite import work, root, report, sdk, cli, sha, relative, record, now, pins, package, sdk_tag

assert __debug__
if len(sys.argv)==3:
    tag,local=sys.argv[1:]
    assert tag.isalnum() and local.isalnum()
    if package:
        assert local==sdk_tag
        target=sdk
    else:
        target=work/local/"libhistory.dylib"
    out=report/tag
    out.mkdir()
    files=[*pins,Path(__file__).resolve(),Path(__file__).parent/"suite.py",root/"tests/cli_desktop_history.py",
           root/"tests/desktop_fixture_sqlite.py",root/"tests/desktop_index_control.py",cli,sdk,target]
    before={relative(p):sha(p) for p in files}
    record(out/"inputs.json",dict(started=now(),inputs=before,argv=sys.argv))
    if package:
        for script in ("hidden.py","suite.py"):
            with (out/script).open("xb") as saved:saved.write(Path(__file__).with_name(script).read_bytes())
    with tempfile.TemporaryDirectory(dir=work/"tmp",prefix="visibility-") as area:
        jobs=[]
        for stage,lib in [("fresh" if package else "before",sdk),("after",target),("index",target)]:
            cmd=[sys.executable,"-Bu",__file__,str(cli),str(lib),stage,area]
            if stage=="index":cmd=[sys.executable,"-Bu","tests/desktop_index_control.py",str(lib)]
            log=out/(stage+".log")
            with log.open("xb") as file:
                status=subprocess.run(cmd,stdout=file,stderr=subprocess.STDOUT,timeout=90).returncode
            jobs.append(dict(command=cmd,exit_code=status,log=relative(log),sha256=sha(log),observed_at=now()))
            print(stage,status,log.read_text()[-650:])
    stable=before=={relative(p):sha(p) for p in files}
    record(out/"observations.json",dict(jobs=jobs,unchanged=stable))
    assert stable and all(j["exit_code"]==0 for j in jobs)
    sys.exit()

sys.path.insert(0,str(root/"tests"))
import cli_desktop_history as h
mode,area=sys.argv[3:]
base=Path(area)/"setup"
creating=mode in ("before","fresh")
if creating:
    base.mkdir()
f=h.Fixture.__new__(h.Fixture)
f.db=f.catalog=None
f.root=base/"data"
if creating:f=h.Fixture(base)
h.sdk.dc_search_filtered.argtypes=[h.P,h.S,h.S,C.c_int64]
h.sdk.dc_search_filtered.restype=h.P
h.sdk.dc_index_pending.argtypes=[h.P,C.c_uint]
h.sdk.dc_index_pending.restype=C.c_int
def hits(word):
    return h.unpack(h.sdk.dc_search_filtered(f.db,word.encode(),None,0))
def source(seq,text,chat="c"):
    return h.unpack(h.sdk.dc_workspace_request(f.db,h.enc(dict(op="index.source",chat=chat,sequence=seq,text=text))))
def seed_twins():
    # 先索引两条相同的可见消息，再只为其中一条补上引用，与身份组的旧索引场景一致。
    h.sdk.dc_transcript_restore.argtypes=[h.P,h.S,h.S,h.S]
    h.sdk.dc_transcript_restore.restype=h.I
    for chat in ("origin","other"):
        body=dict(title="记录"+chat,messages=[dict(role="user",content="记录 snowfalcon"),
            dict(role="assistant",content="第一次答复"),dict(role="user",content="最后一问\n草稿🍃\n"),
            dict(role="assistant",content="不能重放")])
        assert h.sdk.dc_transcript_restore(f.db,chat.encode(),b"local",h.enc(body))
    assert h.sdk.dc_index_pending(f.db,100)==0
    assert sorted(x["chat"] for x in hits("snowfalcon"))==["origin","other"]
    with f.sql() as db:
        state=json.loads(db.execute("SELECT state FROM chats WHERE id='other'").fetchone()[0])
        state["messages"][0]["_dunlin_reference"]=dict(source="synthetic23")
        assert db.execute("UPDATE chats SET state=? WHERE id='other'",(json.dumps(state),)).rowcount==1
def twins(label):
    found=sorted((row["chat"],row["sequence"],row["role"]) for row in hits("snowfalcon"))
    roles=[h.unpack(h.sdk.dc_messages(f.db,key))[0]["role"] for key in (b"origin",b"other")]
    direct=source(0,"记录 snowfalcon","other")
    surrounding=source(1,"第一次答复","other")
    assert surrounding["ok"] and source(0,"记录 snowfalcon","origin")["ok"]
    seq=[row["sequence"] for row in surrounding["data"]]
    print("A05",label,"found",found,"opened",roles,"direct",direct["ok"],"adjacent",seq)
    assert roles==["user","reference"]
    if mode=="before":
        assert found==[("origin",0,"user"),("other",0,"user")] and direct["ok"] and seq==[0,1,2,3]
    else:
        assert found==[("origin",0,"user")] and not direct["ok"] and direct["error"]=="source_changed"
        assert seq==[1,2,3] and "snowfalcon" not in json.dumps(surrounding)
    with f.sql() as db:
        assert not db.execute("SELECT chat FROM run_records").fetchall()
    print("REPRO" if mode=="before" else "PASS","A05",label,"no runs")
def rebuild():
    f.request("index.rebuild")
    for _ in range(16):
        status=h.sdk.dc_index_pending(f.db,25)
        assert status>=0
        if status==0:return
    raise AssertionError("index")
def verify(label):
    anchor=source(3,"anchorpoint")
    assert anchor["ok"]
    hidden=hits("hiddenreference")
    adjacent=[r["sequence"] for r in anchor["data"]]
    valid=hits("displaypiece")
    denied=source(2,"hiddenreference")
    print(label,"reference_hits",len(hidden),"direct_ok",denied["ok"],"adjacent",adjacent,
          "display_labels",[r["sequence"] for r in valid],"system_hits",len(hits("systemframe")),flush=True)
    if mode=="before":
        assert hidden and denied["ok"] and adjacent!=[0,3,8,9]
        print("REPRO baseline hidden hits and reference text admitted")
        return
    assert not hidden and not denied["ok"] and denied["error"]=="source_changed"
    assert adjacent==[0,3,8,9] and [r["text"] for r in anchor["data"]]==["before","anchorpoint","displaypiece 中文","after"]
    assert [r["sequence"] for r in valid]==[8] and not hits("concealedbody")
    assert not hits("systemframe") and not hits("hiddendisplay")
    assert source(8,"displaypiece 中文")["ok"] and not source(8,"concealedbody")["ok"]
    assert [r["sequence"] for r in hits("toolresult")]==[6] and source(6,"toolresult")["ok"]
    assert [r["sequence"] for r in hits("deepneedle")]==[76]
    for pos,body in ((1,"systemframe"),(4,"hiddendisplay"),(4,"concealedbody"),
                     (2,"hiddenreference"),(7,"hiddenreference"),(77,"malformedreference")):
        assert not source(pos,body)["ok"],pos
    print("PASS",label,"both sides skip references before limit, visible labels, tool target, stale reference, page beyond 50")
with f.writer():
    if creating:
        f.chat("c")
        def ref(text="hiddenreference"):
            return dict(role="user",content=text,_dunlin_reference=dict(kind="reference"))
        rows=[dict(role="user",content="before"),dict(role="system",content="systemframe"),ref(),
              dict(role="assistant",content="anchorpoint"),dict(ref("concealedbody"),_dunlin_display="hiddendisplay"),
              dict(role="assistant",content=None,tool_calls=[dict(id="test-call",type="function",function=dict(name="read_file",arguments="{}"))]),
              dict(role="tool",content="toolresult",tool_call_id="test-call"),ref(),dict(role="user",content="concealedbody",_dunlin_display="displaypiece 中文"),
              dict(role="assistant",content="after")]+[ref("deepneedle") for _ in range(66)]
        rows += [dict(role="user",content="deepneedle"),dict(role="assistant",content="malformedreference",_dunlin_reference=None)]
        with f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(dict(active=False,messages=rows)),))
        rebuild()
        seed_twins()
    with f.sql() as db:
        original=db.execute("SELECT state FROM chats WHERE id='c'").fetchone()[0]
    print("state",hashlib.sha256(original.encode()).hexdigest(),"pending",f.request("index.status")["pending"])
    verify(mode)
    twins(mode)
    if mode=="after":
        rebuild()
        verify("rebuilt")
        twins("rebuilt")
        with f.sql() as db:
            changed=json.loads(original)
            changed["messages"][8]["_dunlin_reference"]={"kind":"reference"}
            db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(changed),))
        assert not hits("displaypiece") and not source(8,"displaypiece 中文")["ok"]
        assert [r["sequence"] for r in source(3,"anchorpoint")["data"]]==[0,3,9,76]
        with f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'",(original,))
        print("PASS added reference after indexing, no cache rewrite, recheck at search and excerpt")
    with f.sql() as db:
        assert db.execute("SELECT state FROM chats WHERE id='c'").fetchone()==(original,)
