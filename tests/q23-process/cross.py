"""只增量验证版本刷新后的本机进程、活桥撤销及并发读写。"""
from contextlib import closing
import json
from pathlib import Path
import select
import signal
import sqlite3
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lab import CLI, PROBE, SOLO, Lab
from bridge import Bridge, CATALOG, descriptor
from native import Process
from compact import Compact, MockServer, tree


def watched(lab, command, expect_fork):
    # 只监视自己启动的进程。先在管道等待读取，保证 exec 前观察已经生效。
    args = ["/bin/sh","-c",'read gate && exec "$@"',"q23-wait",*map(str,command)]
    lab.log("watch",cmd=args)
    with closing(select.kqueue()) as queue, subprocess.Popen(
        args, env=lab.env, cwd=lab.dir, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE) as child:
        try:
            mask = select.KQ_NOTE_EXIT | select.KQ_NOTE_EXEC | select.KQ_NOTE_FORK
            event = select.kevent(child.pid,filter=select.KQ_FILTER_PROC,flags=select.KQ_EV_ADD,fflags=mask)
            queue.control([event],0,0)
            child.stdin.write(b"ready\n")
            child.stdin.flush()
            deadline = time.monotonic() + 10
            flags = 0
            while not flags & select.KQ_NOTE_EXIT:
                assert time.monotonic() < deadline
                for notice in queue.control(None, 4, 0.5):
                    assert notice.ident == child.pid and not notice.flags & select.KQ_EV_ERROR
                    flags |= notice.fflags
                    lab.log("notice", pid=child.pid, flags=notice.fflags)
            out, err = child.communicate(timeout=3)
            forked = bool(flags & select.KQ_NOTE_FORK)
            lab.log("observed",pid=child.pid,rc=child.returncode,forked=forked,
                    executed=bool(flags & select.KQ_NOTE_EXEC),stdout=out.decode(),stderr=err.decode())
            assert child.returncode == 0 and flags & select.KQ_NOTE_EXEC
            assert forked == expect_fork
            return out
        finally:
            if child.poll() is None:
                child.kill()


def forks(lab, root):
    # 独立正对照只能派生一个本机 true 进程，不运行任何项目命令。
    watched(lab, ["/bin/sh","-c","/usr/bin/true; exit 0"], True)
    with Process(lab, lab.bins/PROBE, root) as host:
        assert host.read()["identity"] == "local"
        args = ["--desktop-data", root, "--identity", "local", "--json", "command-environment-status"]
        packaged = json.loads(watched(lab,[CLI,*args],False))
        standalone = json.loads(watched(lab,[SOLO,*args],False))
        assert packaged == dict(identity="local",backend="local",local=dict(available=True,reason=None))
        assert standalone == dict(identity="local",backend="unavailable",local=dict(available=False,reason="unsupported_host"))
        assert not host.action("take")["work"]
        lab.passed("I02 positive fork control, no child from packaged or standalone status", entry=packaged,solo=standalone)


def peer(lab, root):
    desc = root/"mcp-server.json"
    with Process(lab,lab.bins/PROBE,root,"--mcp-server") as host:
        assert host.read()["identity"]=="local"
        assert host.action("catalog", rows=CATALOG, ready=True)["ok"]
        sock = descriptor(lab,root,host,True)
        with Bridge(lab,desc) as client:
            client.initialize()
            assert client.call("status")["native_owner_ready"]
            assert client.call("catalog")["models"][0]["id"]=="fixture-model"
            # 不预先关闭桥。切换身份必须令仍在线的原桥退出。
            person = host.action("select",identity="other")
            assert client.proc.wait(timeout=6)==0 and not sock.exists() and not desc.exists()
            assert person["identity"]=="other"
        assert not host.action("take")["work"]
        assert host.action("select",identity="local")["identity"]=="local"
    assert not desc.exists()
    argv=[str(CLI),"--desktop-data",str(root),"--identity","local","owner"]
    lab.log("launch",cmd=argv)
    with subprocess.Popen(argv,env=lab.env,cwd=lab.dir,stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE,stderr=subprocess.PIPE) as owner:
        try:
            assert select.select([owner.stdout],[],[],10)[0]
            line=owner.stdout.readline()
            lab.log("owner-ready",pid=owner.pid,line=line.decode())
            assert line==b"Desktop Command owner ready.\n"
            assert not desc.exists() and (root/"command-server.json").is_file()
            out,err=lab.run([lab.bins/"dunlin-mcp","--descriptor",desc],code=3)
            assert not out and "private native owner unavailable" in err
        finally:
            if owner.poll() is None:
                owner.send_signal(signal.SIGINT)
            try:
                out,err=owner.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                owner.kill()
                raise
            lab.log("owner-exit",rc=owner.returncode,stdout=out.decode(),stderr=err.decode())
            assert owner.returncode==0
    assert not (root/"command-server.json").exists()
    lab.passed("I01 online bridge closed by identity switch and refreshed Command owner cannot advertise MCP")


class Gate(MockServer):
    def __init__(self):
        self.accepted = threading.Event()
        self.release = threading.Event()
        super().__init__()

    def process_request_thread(self,request,address):
        self.accepted.set()
        # 只在连接成功、请求已进入实际存储租约后暂停，避免固定延时猜测进度。
        if not self.release.wait(timeout=6):
            self.errors.append("fixture gate timed out")
        super().process_request_thread(request,address)


def snapshot(lab, c):
    keys = ["--session-owner","local","--model","one","--session","same"]
    cmd = list(map(str,[*c.base,"--events",*keys,"run","in-flight"]))
    lab.log("writer",cmd=cmd)
    with subprocess.Popen(cmd,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                          env=lab.env,cwd=lab.dir) as writer:
        try:
            assert c.server.accepted.wait(5)
            before = tree(c.journal)
            files = list(c.journal.glob("*.json"))
            assert len(files)==1
            current = json.loads(files[0].read_text())
            rows = c.call(*keys,"history")
            assert current["active"] is True
            assert [x["type"] for x in rows] == ["session.started","message.user"]
            assert [rows[1]["data"]] == current["messages"] == [{"role":"user","content":"in-flight"}]
            assert c.call(*keys,"resume",rc=6)["status"]=="busy"
            after = tree(c.journal)
            lab.log("while-held",committed=current,before=before,after=after,writer=writer.pid)
            assert before == after and not c.server.prompts and writer.poll() is None
        finally:
            c.server.release.set()
            try:
                out,err=writer.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                writer.kill()
                raise
            lab.log("writer-exit",rc=writer.returncode,stdout=out.decode(),stderr=err.decode())
        assert writer.returncode==0
    assert c.server.prompts==["in-flight"]
    final=c.call(*keys,"history")
    assert final[:2]==rows and [x["type"] for x in final[2:]]==["message.assistant","session.ended"]
    assert final[2]["data"]["content"]=="reply:in-flight"
    lab.passed("J02 one committed user event while writer held, second writer busy, one final answer",
               before=len(rows),after=len(final),requests=len(c.server.prompts))


def hold(lab,root):
    with Process(lab,lab.bins/PROBE,root) as host, Gate() as server:
        assert host.read()["identity"]=="local"
        threading.Thread(target=server.serve_forever,daemon=True).start()
        try:
            c=Compact(lab,server)
            c.configure()
            target=[CLI,"--desktop-data",root,"--json","--identity","local"]
            def views():
                return [json.loads(lab.run([*target,x])[0]) for x in ("models","sessions")]
            prior=views()
            assert all(x["identity"]=="local" for x in prior)
            assert not prior[1]["chats"] and "mock-local" not in str(prior)
            with closing(sqlite3.connect((root/"conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
                def observe():
                    return [db.execute("PRAGMA data_version").fetchone()[0],
                            sorted(str(p.relative_to(root)) for p in root.rglob("*"))]
                before=observe()
                snapshot(lab,c)
                for bad in (["--config",c.cfg],["--session-owner","local"],["--permissions","request"],
                            ["--image",lab.dir/"none.png"],["--model","one"],["--require-tool","echo"]):
                    out,err=lab.run([*target,*bad,"sessions"],code=64)
                    assert "mock-local" not in out+err and "in-flight" not in out+err
                assert prior==views()
                assert c.call("--session-owner","local","sessions")==["same"]
                after=observe()
                lab.log("desktop-unchanged", before=before, after=after,views=prior)
                assert before==after and not host.action("take")["work"]
                lab.passed("J01/J02 same local owner label cannot bridge models, chat, permissions, image or tool policy",
                           desktopChats=len(prior[1]["chats"]),compactSessions=1,dataVersion=before[0])
        finally:
            server.release.set()
            server.shutdown()
            lab.log("loopback",address=server.server_address,prompts=server.prompts)


if __name__ == "__main__":
    lab=Lab(sys.argv[1],sys.argv[2])
    for case in sys.argv[3:]:
        root=lab.dir/case
        assert case in ("forks","peer","hold")
        root.mkdir(mode=0o700)
        {"forks":forks,"peer":peer,"hold":hold}[case](lab,root)
    lab.finish()
