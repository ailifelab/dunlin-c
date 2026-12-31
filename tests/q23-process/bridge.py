"""独立 stdio 桥连生产 Swift 本机服务。使用合成的目录和宿主回执，不提交模型或授权。"""
import json
import os
import select
import signal
import stat
import subprocess
import sys
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parent))
from native import Process
from lab import CLI, PROBE, LIB, ROOT, Lab, digest

CATALOG = {
    "providers":[{"id":"fixture-provider","name":"Local","routeID":"route"}],
    "models":[{"id":"fixture-model","name":"Sample","providerID":"fixture-provider",
               "model":"fixture","credential":"NOT-PUBLIC"}],
    "projects":[{"id":"fixture-project","name":"Project","available":True,"path":"NOT-PUBLIC"}]}
FIELDS = {
    "status": ([],[]), "catalog": ([],[]),
    "start_task": (["request_id","prompt"],["model_id","project_id","tools"]),
    "task_status": (["task_id"],["offset","limit"]),
    "continue_task": (["request_id","task_id"],[]), "cancel_task": (["task_id"],[])}
START = dict(request_id="one",prompt="合成 · 中文\nLine 2",model_id="fixture-model",
             project_id="fixture-project",tools="ask")


class Bridge(Process):
    def __init__(self, lab, descriptor):
        super().__init__(lab, lab.bins/"dunlin-mcp","--descriptor",descriptor)
        self.serial=0

    def rpc(self, method, **params):
        self.serial+=1
        reply=self.send(dict(jsonrpc="2.0",id=self.serial,method=method,params=params))
        assert reply["jsonrpc"]=="2.0" and reply["id"]==self.serial
        return reply

    def initialize(self):
        assert self.rpc("tools/list")["error"]["code"]==-32002
        response=self.rpc("initialize",protocolVersion="2025-11-25",capabilities={},
                          clientInfo={"name":"local-stdio","version":"1"})["result"]
        assert response["protocolVersion"]=="2025-11-25"
        self.send({"jsonrpc":"2.0","method":"notifications/initialized"},False)
        tools=self.rpc("tools/list")["result"]["tools"]
        assert len(tools)==6 and {t["name"] for t in tools}=={"dunlin_"+x for x in FIELDS}
        for row in tools:
            required,optional=FIELDS[row["name"][7:]]
            schema=row["inputSchema"]
            assert schema["type"]=="object" and schema["additionalProperties"] is False
            assert set(schema["required"])==set(required)
            assert set(schema["properties"])==set(required+optional)
            if row["name"]=="dunlin_start_task":
                assert schema["properties"]["prompt"]["maxLength"]==16384
                assert set(schema["properties"]["tools"]["enum"])=={"none","ask"}

    def call(self, name, error=None, **kw):
        r=self.rpc("tools/call",name="dunlin_"+name,arguments=kw)
        assert "NOT-PUBLIC" not in str(r) and "PRIVATE-MARKER" not in str(r)
        result=r["result"]
        assert result["isError"]==(error is not None), r
        obj=json.loads(result["content"][0]["text"])
        if error:
            assert obj["error"]==error, obj
        return obj


def descriptor(lab, root, host, mcp):
    def record(name):
        p=root/(name+"-server.json")
        assert stat.S_IMODE(p.stat().st_mode)==0o600 and p.stat().st_uid==os.geteuid()
        row=json.loads(p.read_text())
        assert set(row)=={"pid","instance","protocol","socket"} and row["pid"]==host.proc.pid
        assert row["protocol"]=="dunlin."+name+".local.v1"
        socket=Path(row["socket"])
        info=socket.stat()
        assert socket.is_socket() and stat.S_IMODE(info.st_mode)==0o600 and info.st_uid==os.geteuid()
        assert stat.S_IMODE(socket.parent.stat().st_mode)==0o700
        lab.log("descriptor",name=name,info=row,mode="0600",socket_mode="0600",directory_mode="0700")
        return row
    command=record("command")
    if mcp:
        other=record("mcp")
        assert other["instance"]==command["instance"] and other["socket"]==command["socket"]
    else:
        assert not (root/"mcp-server.json").exists()
    return Path(command["socket"])


def run(lab):
    root=lab.dir/"identity"
    root.mkdir(mode=0o700)
    desc=root/"mcp-server.json"
    bridge=lab.bins/"dunlin-mcp"
    def refuse(target=desc, code=3, more=()):
        out,err=lab.run([bridge,"--descriptor",target,*more],code=code)
        assert not out and err.startswith("Dunlin MCP:")
    def command(*args,identity="local",rc=0):
        out,err=lab.run([CLI,"--desktop-data",root,"--identity",identity,"--json",*args],code=rc)
        assert "NOT-PUBLIC" not in out+err
        return json.loads(out) if out else None
    def ready(host):
        assert host.action("catalog",rows=CATALOG,ready=True)["ok"]
    def peer(host):
        with Bridge(lab,desc) as client:
            client.initialize()
            check=client.call("status")
            assert check["native_owner_ready"] and check["approval"]=="native-only"
            return check
    refuse("relative",2)
    refuse(code=2,more=("--approve",))
    with Process(lab,lab.bins/PROBE,root) as host:
        opening=host.read()
        assert opening["identity"]=="local"
        socket=descriptor(lab,root,host,False)
        ready(host)
        assert command("catalog") is not None
        refuse()
        refuse(root/"command-server.json")
        assert not host.action("take")["work"]
    assert not socket.exists()
    # 单独启动真实的随包 Command 所有者，也不能暗中发布入站 MCP。
    cmd=[str(CLI),"--desktop-data",str(root),"--identity","local","owner"]
    lab.log("launch",cmd=cmd)
    with subprocess.Popen(cmd,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                          cwd=lab.dir,env=lab.env) as child:
        try:
            assert select.select([child.stdout],[],[],10)[0]
            line=child.stdout.readline()
            lab.log("owner-ready",line=line.decode(),pid=child.pid)
            assert line==b"Desktop Command owner ready.\n"
            assert (root/"command-server.json").exists()
            assert not desc.exists()
            refuse()
        finally:
            if child.poll() is None:
                child.send_signal(signal.SIGINT)
            out,err=child.communicate(timeout=12)
            lab.log("exit",pid=child.pid,rc=child.returncode,stdout=out.decode(),stderr=err.decode())
        assert child.returncode==0
    assert not (root/"command-server.json").exists()
    lab.passed("I01 Swift default and actual CLI owner publish Command only; other descriptors refused")
    with Process(lab,lab.bins/PROBE,root,"--mcp-server") as host:
        row=host.read()
        assert row["identity"]=="local"
        socket=descriptor(lab,root,host,True)
        desc.chmod(0o644)
        try: refuse()
        finally: desc.chmod(0o600)
        with Bridge(lab,desc) as client:
            client.initialize()
            assert not client.call("status")["native_owner_ready"]
            client.call("start_task","native_owner_not_ready",**START)
            ready(host)
            status=client.call("status")
            assert status==dict(approval="native-only",native_owner_ready=True,storage_fault=False,
                                retained_tasks=0,task_limit=128)
            public=client.call("catalog")
            assert public["models"]==[dict(id="fixture-model",name="Sample")]
            assert public["projects"]==[dict(id="fixture-project",name="Project",available=True)]
            assert host.action("catalog",rows=None,ready=False)=={"ok":False}
            assert not client.call("status")["native_owner_ready"]
            client.call("start_task","native_owner_not_ready",**START)
            ready(host)
            assert client.rpc("tools/call",name="dunlin_status",arguments={},task={})["error"]["code"]==-32602
            bad="arguments_do_not_match_advertised_schema"
            for extra in (dict(approval="terminal"),dict(ptc_only=True),dict(model_url="local"),
                          dict(prompt="x"*16385),dict(request_id="bad key"),dict(tools="full-access")):
                client.call("start_task",bad,**(START|extra))
            client.call("start_task","registered_project_required_for_tools",request_id="plain",prompt="ask",tools="ask")
            assert client.call("status")["retained_tasks"]==0 and not host.action("take")["work"]
            lab.passed("I01 handshake, six complete schemas, native-only review, readiness, catalog revocation and limits")
            first=client.call("start_task",**START)
            assert first["state"]=="queued"
            key=first["id"]
            work=host.action("take")["work"]
            assert work["id"]==key and work["operation"]=="start"
            assert all(work[k]==START[k] for k in ("prompt","model_id","project_id","tools"))
            assert host.action("take")["work"] is None
            assert host.action("bind",id=key)["ok"]
            assert host.action("phase",id=key,phase="waiting_approval")["ok"]
            assert client.call("task_status",task_id=key)["state"]=="waiting_approval"
            client.call("task_status",bad,task_id=key,approve=True)
            client.call("continue_task","native_review_required_or_not_budget_paused",task_id=key,request_id="early")
            assert client.call("task_status",task_id=key)["state"]=="waiting_approval"
            client.call("cancel_task",task_id=key)
            assert host.action("cancelled",id=key)["cancelled"]
            host.action("finish",id=key,result={"status":"cancelled"})
            assert client.call("start_task",**START)["state"]=="cancelled"
            client.call("start_task","request_id_conflict",**(START|dict(prompt="changed")))
            assert host.action("take")["work"] is None
            lab.passed("I01 Swift takes valid prompt once, reports waiting approval, bridge cannot approve, cancel becomes durable")
            second=client.call("start_task",request_id="second",prompt="pause")["id"]
            native=host.action("take")["work"]
            assert native["id"]==second and native["tools"]=="none"
            assert host.action("bind",id=second)["ok"]
            host.action("finish",id=second,result={"status":"round_paused"})
            assert client.call("task_status",task_id=second)["state"]=="waiting_budget"
        assert host.action("detach")["closed"] and not desc.exists() and not socket.exists()
        refuse()
        assert host.action("attach")["identity"]=="local"
        ready(host)
        socket=descriptor(lab,root,host,True)
        with Bridge(lab,desc) as client:
            client.initialize()
            assert client.call("task_status",task_id=key)["state"]=="cancelled"
            assert host.action("take")["work"] is None
            resume=dict(task_id=second,request_id="continue-second")
            assert client.call("continue_task",**resume)["state"]=="queued"
            next_action=host.action("take")["work"]
            assert next_action["operation"]=="continue" and next_action["id"]==second
            client.call("continue_task",**resume)
            assert host.action("take")["work"] is None
            text="中文 💬\n"*12+"PRIVATE-MARKER"
            host.action("finish",id=second,result={"status":"completed","text":text},marker="PRIVATE-MARKER")
            assert client.call("task_status",task_id=second,offset=1)["result_error"]=="invalid_utf8_offset"
            pieces=[]
            offset=0
            while True:
                value=client.call("task_status",task_id=second,offset=offset,limit=17)
                assert value["state"]=="completed" and value["credential_redacted"]
                pieces.append(value["text"])
                assert offset<value["next_offset"]<=offset+17
                offset=value["next_offset"]
                if not value["has_more"]:break
            expected=text.replace("PRIVATE-MARKER","[credential redacted]")
            assert "".join(pieces)==expected and offset==len(expected.encode())
            pending=client.call("start_task",request_id="pending",prompt="do not replay")["id"]
        assert host.action("take")["work"]["id"]==pending
        assert host.action("take")["work"] is None
        assert host.action("detach")["closed"]
        refuse()
        host.action("attach")
        ready(host)
        with Bridge(lab,desc) as client:
            client.initialize()
            job=client.call("task_status",task_id=pending)
            assert job["state"]=="interrupted" and job["native_recovery_required"]
            client.call("continue_task","native_review_required_or_not_budget_paused",task_id=pending,request_id="forbidden")
            assert host.action("take")["work"] is None
        lab.passed("I01 disconnect retained work; cold pause, exact continuation, redacted UTF8 paging and interruption no replay",
                   pages=len(pieces),bytes=offset)
        socket=descriptor(lab,root,host,True)
        new=host.action("select",identity="other")
        selected=Path(new["directory"])
        assert new["identity"]=="other" and new["epoch"]>row["epoch"]
        assert not desc.exists() and not socket.exists()
        refuse()
        ready(host)
        descriptor(lab,selected,host,True)
        with Bridge(lab,selected/"mcp-server.json") as client:
            client.initialize()
            assert client.call("status")["retained_tasks"]==0
            client.call("task_status","native_task_not_found",task_id=second)
        assert host.action("select",identity="local")["identity"]=="local"
        ready(host)
        assert not (selected/"mcp-server.json").exists()
        assert peer(host)["retained_tasks"]==3
        with Bridge(lab,desc) as client:
            client.initialize()
            assert client.call("task_status",task_id=second)["text"]==expected
        assert host.action("take")["work"] is None
        files=list((root/"MCP Jobs").glob("*.json"))
        assert len(files)==3 and all(stat.S_IMODE(f.stat().st_mode)==0o600 for f in files)
        lab.log("journals",files={p.name:digest(p) for p in files})
    refuse()
    assert not desc.exists() and not (root/"command-server.json").exists()
    lab.passed("I01 selected identity and switch back, no cross-person results, private journals, descriptor removed")


if __name__=="__main__":
    lab=Lab(sys.argv[1],sys.argv[2])
    run(lab)
    for case in ("mcp_server.py","mcp_server_negative.py"):
        lab.run([sys.executable,"-IBu",ROOT/"tests"/case,LIB,lab.bins/"dunlin-mcp"],timeout=60)
        lab.passed("I01 existing "+case)
    lab.finish()
