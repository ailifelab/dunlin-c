"""新帮助分段和命令路由的拒绝回归。仅运行状态查询或解析无效参数。"""
from contextlib import closing
import json
import sqlite3
from lab import CLI, PROBE
from native import Process


def run(case):
    root=case.dir/"owner"
    root.mkdir()
    raw,err=case.run([CLI,"--json","help"])
    assert not err
    help_text=json.loads(raw)["help"]
    parts=["--session-owner TOKEN", "--persistent-shell to terminal-approved", "--local-knowledge owner",
           "Options: --config FILE", "session-delete-stopped CHAT", "command-environment-status",
           "--project-inbox ", "/permissions reset"]
    offsets=[help_text.index(p) for p in parts]
    assert offsets==sorted(offsets)
    assert help_text.count("command-environment-status")==1
    for flag in ("--help","-h"):
        text,err=case.run([CLI,"--json",flag])
        assert not err and json.loads(text)=={"help":help_text}
    out,err=case.run([CLI,"--help"])
    assert not err and out==help_text+"\n"
    case.passed("J01 split help complete and ordered across JSON aliases and plain stdout",
                length=len(help_text.encode()), offsets=offsets)
    with Process(case,case.bins/PROBE,root) as host:
        assert host.read()["identity"]=="local"
        cmd=[CLI,"--desktop-data",root,"--identity","local","--json"]
        status="command-environment-status"
        def query():
            out,err=case.run([*cmd,status])
            assert not err and json.loads(out)==dict(identity="local",backend="local",
                                                     local=dict(available=True,reason=None))
            return out
        with closing(sqlite3.connect((root/"conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
            def snapshot():
                return (db.execute("PRAGMA data_version").fetchone()[0],sorted(p.name for p in root.iterdir()))
            before=snapshot()
            first=query()
            options=[["--approval-default","no"],["--permissions","request"],["--session-owner","local"],
                     ["--project-inbox"],["--reference","synthetic.txt","0"*64],
                     ["--persistent-shell"],["--ptc-only"],["--terminal-approval","--persistent-shell"],
                     ["--terminal-approval","--ptc-only"],["--local-knowledge"],["--compat-assets",case.dir],
                     ["--identity","local"],["--desktop-data",root],["--stdin","--stdin"]]
            for bad in options:
                out,err=case.run([*cmd,*bad,status],code=64,body=b"not-a-confirmation")
                assert "not-a-confirmation" not in err+out
                if out:
                    assert json.loads(out)["status"]=="error"
                else:
                    assert err.startswith("Dunlin Command")
            assert first==query() and not host.action("take")["work"]
            after=snapshot()
            assert before==after and not (root/"mcp-server.json").exists()
            case.passed("I01/I02 14 mixed flags denied with same live owner, no dispatch or state changes",
                        rejected=len(options),before=before,after=after)
