"""mac2 增量边界。使用私有宿主、正式服务接口及显式拒绝，不提交审批。"""
import ctypes as C
import json
import os
from pathlib import Path
import plistlib
import pty
import shutil
import subprocess
import termios
import threading
from contextlib import contextmanager

import lab
from bridge import Bridge, CATALOG, START
from compact import Compact, MockServer, tree
from model_e2e import finish_terminal, read_until
from native import Process


def drain(case, root):
    # 进程内只加载本次指定的已核对产物。通过独立 stdio 客户端核实公开结果。
    sdk = C.CDLL(str(lab.LIB))
    ptr, text, num = C.c_void_p, C.c_char_p, C.c_int
    calls = {
        "open_modes": ([text,num,num],ptr), "close": ([ptr],None), "drain": ([ptr],None),
        "catalog": ([ptr,text,num],num), "take": ([ptr],ptr),
        "bind": ([ptr,text,text,text,text],num), "progress": ([ptr,text,text],num),
        "review_begin": ([ptr,text,text,text,C.c_uint],num),
        "cancelled": ([ptr,text],num), "finish": ([ptr,text,text,text,C.c_size_t,num],num)}
    for name,(args,ret) in calls.items():
        f=getattr(sdk,"dc_native_service_"+name)
        f.argtypes=args
        f.restype=ret
    sdk.dc_free.argtypes=[ptr]
    sdk.dc_free.restype=None

    @contextmanager
    def owner():
        handle=sdk.dc_native_service_open_modes(os.fsencode(root),1,0)
        assert handle
        try:
            assert (root/"mcp-server.json").is_file() and not (root/"command-server.json").exists()
            assert sdk.dc_native_service_catalog(handle,json.dumps(CATALOG).encode(),1)==1
            yield handle
        finally:
            sdk.dc_native_service_close(handle)
        assert not (root/"mcp-server.json").exists()

    def take(handle):
        address=sdk.dc_native_service_take(handle)
        if not address:
            case.log("take",work=None)
            return None
        try:
            work=json.loads(C.string_at(address))
            case.log("take",work=work)
            return work
        finally:
            sdk.dc_free(address)

    desc=root/"mcp-server.json"
    with owner() as host, Bridge(case,desc) as a, Bridge(case,desc) as b:
        a.initialize()
        b.initialize()
        first=a.call("start_task",**START)
        task=first["id"]
        key=task.encode()
        assert first["state"]=="queued" and b.call("start_task",**START)["id"]==task
        b.call("start_task","native_task_already_active",request_id="different",prompt="blocked")
        assert b.call("status")["retained_tasks"]==1
        sdk.dc_native_service_drain(host)
        sdk.dc_native_service_drain(host)
        case.log("drain",count=2,library=str(lab.LIB))
        assert not a.call("status")["native_owner_ready"]
        assert b.call("start_task",**START)["id"]==task
        b.call("start_task","native_owner_not_ready",request_id="after",prompt="blocked")
        item=take(host)
        assert item["id"]==task and item["operation"]=="start" and take(host) is None
        assert sdk.dc_native_service_bind(host,key,b"native",b"fixture-model",b"fixture-project")==1
        assert sdk.dc_native_service_progress(host,key,b"waiting_credential")==1
        assert b.call("task_status",task_id=task)["state"]=="waiting_credential"
        # MCP 任务不能改走 Command 终端复核。只请求检查，不作任何允许决定。
        reviewed=sdk.dc_native_service_review_begin(host,key,b"echo",b'{"text":"local"}',1000)
        case.log("review_begin",task=task,rc=reviewed)
        assert reviewed==0
        assert sdk.dc_native_service_progress(host,key,b"running")==1
        assert sdk.dc_native_service_finish(host,key,b"waiting_budget",b"",0,0)==1
        assert a.call("task_status",task_id=task)["state"]=="waiting_budget"
        b.call("continue_task","native_owner_not_ready",request_id="resume-drain",task_id=task)
        assert take(host) is None
        assert a.call("cancel_task",task_id=task)["state"]=="cancelled"
        assert sdk.dc_native_service_cancelled(host,key)==1
        assert sdk.dc_native_service_finish(host,key,b"completed",b"lost",4,0)==0
        assert b.call("task_status",task_id=task)["state"]=="cancelled"
    with owner() as host, Bridge(case,desc) as c:
        c.initialize()
        assert c.call("status")["native_owner_ready"]
        assert c.call("task_status",task_id=task)["state"]=="cancelled"
        fresh=c.call("start_task",request_id="after",prompt="blocked")
        assert fresh["state"]=="queued" and fresh["id"]!=task
        assert c.call("cancel_task",task_id=fresh["id"])["state"]=="cancelled"
        assert take(host) is None
    case.passed("I01 two clients, one dispatch, repeat drain, no terminal review, cancel durable and reopen",
                library=lab.rel(lab.LIB),accepted=2,delivered=1)


def wrong_host(case,root):
    # 完整复用私有探针，只有外层测试包身份不同，不修改或重签任何项目助手。
    extra=case.dir/"OtherHost.app"
    shutil.copytree(case.bins/"Probe.app",extra,symlinks=True)
    plist=extra/"Contents/Info.plist"
    values=plistlib.loads(plist.read_bytes())
    values["CFBundleIdentifier"]="org.example.q23.host"
    plist.write_bytes(plistlib.dumps(values))
    case.run(["/usr/bin/codesign","--force","--sign","-","--timestamp=none",extra])
    case.run(["/usr/bin/codesign","--verify","--strict","--deep",extra])
    copied=extra/"Contents/Helpers"/lab.HELPER.name
    assert tree(copied)==tree(lab.HELPER)
    case.log("other-host",info=values,sha256=lab.digest(extra/"Contents/MacOS/Probe"),helper=tree(copied))
    with Process(case,extra/"Contents/MacOS/Probe",root,"--no-service") as host:
        assert host.read()["identity"]=="local"
        status=host.action("status")
        assert status==dict(ok=True,valid=True,backend="unavailable",
                           local=dict(available=False,reason="unsupported_host"))
        out,_=case.run([lab.CLI,"--desktop-data",root,"--identity","local","--json","command-environment-status"])
        assert json.loads(out)==dict(identity="local",backend="local",local=dict(available=True,reason=None))
        assert host.action("status")==status
    case.passed("I02 intact helper and valid signature under unrelated host rejected, bundled CLI independent")


def deny(case,c):
    args=[str(a) for a in (*c.base,"--events","--permissions","request","--session-owner","reviewer",
                            "--session","decline","chat")]
    master,slave=pty.openpty()
    terminal=termios.tcgetattr(slave)
    case.log("pty.start",cmd=args)
    child=subprocess.Popen(args,env=case.env,cwd=case.dir,stdin=slave,stderr=slave,stdout=subprocess.PIPE)
    def enter(line,marker):
        if line is not None:
            assert os.write(master,line)==len(line)
        data=read_until(master,marker)
        case.log("pty",line=None if line is None else line.decode(),output=data.decode("utf8","backslashreplace"))
        return data
    try:
        enter(None,b"> ")
        enter(b"/permissions no\n",b"> ")
        question=enter(b"write\n",b"Type yes to allow once: ")
        assert all(x in question for x in (b"write_file",b"created",b"approved",b"[yes/No]"))
        assert not (c.work/"created").exists()
        enter(b"n\n",b"> ")
        assert b"current process grants: {}" in enter(b"/permissions\n",b"> ")
        assert not (c.work/"created").exists()
        assert os.write(master,b"/exit\n")==6
        out,tail=finish_terminal(child,master,timeout=8)
        case.log("pty.exit",line="/exit",rc=child.returncode,stdout=out.decode(),tail=tail.decode())
        assert child.returncode==0 and termios.tcgetattr(slave)==terminal
    finally:
        if child.poll() is None:
            child.kill()
            child.wait(timeout=5)
        os.close(master)
        os.close(slave)
    events=list(map(json.loads,out.splitlines()))
    assert events[-1]["status"]=="denied" and events[-1]["session"]=="decline"
    history=c.call("--session-owner","reviewer","--session","decline","history")
    assert len([r for r in history if r["type"]=="tool.result" and
                r["data"]["content"]=="permission denied"])==1
    assert tree(c.work)=={} and c.server.prompts==["write"]
    case.passed("J01/J02 interactive explicit denial, no grant, durable denied tool receipt, no created file")


def boundaries(case,root):
    with MockServer() as server:
        threading.Thread(target=server.serve_forever,daemon=True).start()
        try:
            c=Compact(case,server)
            # 无写端的 FIFO 不能阻塞配置读取，拒绝时不访问任何端点。
            fifo=root/"pipe"
            os.mkfifo(fifo,0o600)
            out,_=case.run([lab.CLI,"--config",fifo,"--json","validate"],code=64,timeout=5)
            assert json.loads(out)["status"]=="error"
            for value in ('{"model":"first","model":"second"}','{"plugins":null}','{}#'):
                c.cfg.write_text(value)
                case.log("invalid-profile",text=value)
                assert c.call("validate",rc=64)["status"]=="error"
                assert c.cfg.read_text()==value
            c.configure(max_tokens=4194304)
            assert c.call("validate")["status"]=="valid"
            c.configure(max_message_bytes=4096)
            bad=("🌿"*1024+"X").encode()
            assert len(bad)==4097
            before=tree(c.journal)
            for body in (bad,bad[:-2],b" \t\r\n",b"prefix\x00suffix"):
                result=c.call("--session","rejected","--stdin","run",rc=64,body=body)
                assert result["status"]=="error"
            assert tree(c.journal)==before and not server.prompts
            case.passed("J01/J02 FIFO and malformed configs, macOS token cap, multibyte overflow pre-dispatch",
                        wire=0,journalFiles=len(before))
            c.configure()
            deny(case,c)
        finally:
            server.shutdown()
            case.log("loopback",address=server.server_address,prompts=server.prompts)


def run(case,tests):
    actions={"drain":drain,"wrong-host":wrong_host,"boundaries":boundaries}
    assert tests
    for name in tests:
        assert name in actions
        root=case.dir/name
        root.mkdir(mode=0o700)
        actions[name](case,root)
