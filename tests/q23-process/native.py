"""在同一临时身份内运行签名 Swift 宿主、真实 Command 和独立生产 MCP 桥。"""
from pathlib import Path
import json
import os
import select
import shutil
import sqlite3
import stat
import subprocess
import sys
import time
from contextlib import closing

sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import APP, CLI, HELPER, NESTED, PROBE, ROOT, SOLO, LIB, Lab, digest


class Process:
    def __init__(self, lab, *cmd):
        self.lab = lab
        self.cmd = [str(x) for x in cmd]
        self.proc = None

    def __enter__(self):
        self.lab.log("launch", cmd=self.cmd)
        self.err = (self.lab.dir/("stderr-"+str(time.monotonic_ns()))).open("x+b")
        self.proc = subprocess.Popen(self.cmd, cwd=self.lab.dir, env=self.lab.env, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=self.err, bufsize=0)
        self.pending = b""
        return self

    def __exit__(self, kind, value, tb):
        p = self.proc
        if p.poll() is None:
            p.stdin.close()
        try:
            p.wait(timeout=6)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait(timeout=4)
        self.err.seek(0)
        err = self.err.read().decode("utf8","replace")
        self.err.close()
        rest = self.pending+p.stdout.read()
        self.lab.log("exit", pid=p.pid, rc=p.returncode, stdout=rest.decode("utf8","replace"), stderr=err)
        if kind is None:
            assert p.returncode == 0 and not rest, (p.returncode,rest[:128],err[:640])

    def read(self):
        p = self.proc
        deadline = time.monotonic()+14
        while b"\n" not in self.pending:
            assert select.select([p.stdout],[],[],max(0,deadline-time.monotonic()))[0], self.cmd
            data = os.read(p.stdout.fileno(), 65536)
            assert data, (self.cmd,p.poll())
            self.pending += data
            assert len(self.pending)<2*1024*1024
        raw,self.pending=self.pending.split(b"\n",1)
        self.lab.log("stdout",pid=p.pid,line=raw.decode())
        return json.loads(raw)

    def send(self, doc, expect=True):
        line = json.dumps(doc,ensure_ascii=False)
        self.lab.log("stdin",pid=self.proc.pid,line=line)
        self.proc.stdin.write((line+"\n").encode())
        if expect:
            return self.read()

    def action(self, op, **kw):
        return self.send(dict(op=op,**kw))


def environment(lab):
    root = lab.dir/"identity"
    root.mkdir(mode=0o700)
    for path in (APP, HELPER, NESTED.parents[2],lab.bins/"Probe.app",lab.bins/"NoHelper.app"):
        lab.run(["/usr/bin/codesign","--verify","--strict","--deep",path])
    helper = HELPER/"Contents/MacOS"
    for fname in ("dunlin-project-command","dunlin-project-command-supervisor"):
        original = helper/fname
        assert digest(original)==digest(lab.bins/"Probe.app/Contents/Helpers"/HELPER.name/"Contents/MacOS"/fname)
    lab.passed("I02 five signed bundles, unchanged production helper and supervisor")
    command = "command-environment-status"
    def invoke(*opts, identity="local", rc=0, cli=CLI, extra=()):
        flags = [] if identity is None else ["--identity",identity]
        out,err = lab.run([cli,"--desktop-data",root,"--json",*flags,*opts,command,*extra],code=rc,
                          body=b"fixture-stdin-ignored\n")
        for marker in (str(lab.dir), "fixture-stdin-ignored", "SecStaticCode", "org.dunlin.", "Dunlin Project Command.app"):
            assert marker not in out+err, marker
        if not out:
            assert rc==64 and err.startswith("Dunlin Command")
            return
        assert len(out.splitlines())==1
        data = json.loads(out)
        if rc:
            assert set(data)=={"status","text"} and data["status"]=="error",data
            return
        assert data.pop("identity")==identity
        return data

    def check(host, reason=None):
        # 内核仅观察自己创建的宿主是否派生进程，不枚举系统进程。
        with closing(select.kqueue()) as queue:
            watch = select.kevent(host.proc.pid, filter=select.KQ_FILTER_PROC, flags=select.KQ_EV_ADD,
                                  fflags=select.KQ_NOTE_FORK)
            queue.control([watch],0,0)
            reply = host.action("status")
            assert not queue.control(None,1,0)
            lab.log("host-query", pid=host.proc.pid, fork=False)
        assert reply.pop("ok") and reply.pop("valid")
        assert reply == {"backend":"unavailable" if reason else "local",
                         "local":{"available":reason is None,"reason":reason}},reply
        return reply

    def window(host,label):
        panel = host.action("window")
        src = lab.dir/("panel-"+str(host.proc.pid)+".png")
        assert panel["panel"]==src.name and src.is_file()
        dest = lab.out/(label+".png")
        shutil.copyfile(src,dest)
        lab.log("offscreen",sha256=digest(dest),**panel)
        print("PANEL",label,panel,flush=True)
        assert not panel["visible"] and panel["width"]>0
        assert panel["first"]==1 and panel["refresh"]==1, panel

    def fingerprint(db):
        # 同一只读连接的数据版本能发现所有其他连接的提交，另核实任务、目录和文件。
        return [db.execute("PRAGMA data_version").fetchone()[0],
                db.execute("select count(*) from sqlite_master where name='remote_hosts'").fetchone()[0],
                sorted(p.name for p in root.iterdir())]
    with Process(lab,lab.bins/PROBE,root) as host:
        opening = host.read()
        assert opening["identity"]=="local" and opening["service"]
        assert (root/"command-server.json").exists() and not (root/"mcp-server.json").exists()
        with closing(sqlite3.connect((root/"conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
            before = fingerprint(db)
            status = check(host)
            assert invoke()==status
            window(host,"available")
            assert check(host)==invoke()
            standalone = invoke(cli=SOLO)
            assert standalone=={"backend":"unavailable","local":{"available":False,"reason":"unsupported_host"}}
            lab.passed("I02 production Swift workspace and embedded command agree, standalone separate",
                       status=status, standalone=standalone)
            assert host.action("status",mode="wrong")["ok"] is False
            assert host.action("status",mode="extra")=={"ok":False,"error":"invalid_request"}
            assert host.action("status",mode="epoch")=={"ignored":True}
            invoke(identity=None,rc=64)
            invoke(identity="other",rc=69)
            for args in (("--revision","0"),("--stdin",),("--permissions","request"),("--terminal-approval",),
                         ("--chat-permissions",),("--config","fixture-config"),("--events",),("--session","foreign")):
                invoke(*args,rc=64)
            invoke(extra=["extra"],rc=64)
            flag = root/"guest.locked"
            flag.touch(mode=0o600, exist_ok=False)
            try:
                invoke(rc=69)
            finally:
                flag.unlink()
            after = fingerprint(db)
            assert after==before and before[1]==0
            assert not list((root/"MCP Jobs").glob("*.json"))
            lab.passed("I02 wrong identity, stale epoch, invalid query, guest and option refusals; no commits",
                       before=before, after=after)
        second = host.action("select",identity="other")
        assert second["identity"]=="other" and second["epoch"]>opening["epoch"]
        invoke(rc=69)
        assert check(host)==invoke(identity="other")
        assert host.action("detach")["closed"]
        assert status==invoke(identity="other")
    with Process(lab,lab.bins/"NoHelper.app/Contents/MacOS/Probe",root,"--no-service") as host:
        assert host.read()["identity"]=="other"
        missing=check(host,"helper_unavailable")
        assert invoke(identity="other")==status
        window(host,"missing")
        lab.passed("I02 signed host without helper, embedded client retains own status, reopened selected identity",missing=missing)
    assert not (root/"command-server.json").exists()


if __name__ == "__main__":
    lab = Lab(sys.argv[1],sys.argv[2])
    environment(lab)
    lab.finish()
