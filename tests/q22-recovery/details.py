"""受保护的 G01 工具查看，单独控制终端，stdout 与 stderr 分别断言。"""
import json
import os
import pty
import select
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from recovery import h

CHAT = "owned"
BASE = 2**40
CMD = ("history-tool", CHAT, BASE, "review")
SECRET = "forbidden-marker"
HIDDEN = [SECRET.encode(), b"private-argument", b"private-approved", b"private-response"]


def foreground(f, *args, response=b"show\n", code=0, during=None, prompt=True):
    master, slave = pty.openpty()
    try:
        # 子进程只将本次新开的伪终端设为控制终端。标准输出单独收集验证无正文。
        launch = "import os,sys;os.login_tty(int(sys.argv[1]));os.dup2(int(sys.argv[2]),1);os.execv(sys.argv[3],sys.argv[3:])"
        receive, send = os.pipe()
        try:
            with subprocess.Popen([sys.executable, "-IBc", launch, str(slave), str(send), *f.command(args, "local")],
                                  stdin=subprocess.DEVNULL, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                  pass_fds=(slave, send), env=f.env, cwd=f.base) as process:
                os.close(send)
                send = -1
                display = b""
                deadline = time.monotonic() + 12
                try:
                    sent = False
                    while time.monotonic() < deadline:
                        readable = select.select([master, receive], [], [], 0.5)[0]
                        if master in readable:
                            part = os.read(master, 65536)
                            if not part:
                                break
                            display += part
                        if not sent and b"to confirm [cancel]" in display:
                            assert prompt and all(word not in display for word in HIDDEN)
                            assert b"Identity local" in display and b"chat " + args[1].encode() in display
                            assert str(args[2]).encode() in display and b"write_file" in display
                            if during:
                                during()
                            os.write(master, response)
                            sent = True
                        if receive in readable:
                            break
                    raw = os.read(receive, 65536) if select.select([receive], [], [], 1)[0] else b""
                    extra = process.communicate(timeout=3)[1]
                    while select.select([master], [], [], 0)[0] and time.monotonic() < deadline:
                        part = os.read(master, 65536)
                        if not part:
                            break
                        display += part
                    assert process.returncode == code and sent == prompt, (process.returncode, sent, prompt)
                    assert SECRET.encode() not in display + raw + extra
                    assert not any(word in raw + extra for word in HIDDEN) and not extra
                    result = h.check_output(raw, extra, args, code, code, "local", False)
                    if code:
                        assert not any(word in display for word in HIDDEN)
                    return display, result
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait()
        finally:
            if send != -1:
                os.close(send)
            os.close(receive)
    finally:
        os.close(master)
        os.close(slave)


def seed(f):
    # 离线历史样本，没有活动运行或待批提案。过期的历史批准仅用于标签与参数核对。
    raw = json.dumps({"text": "private-argument\x1b[2J\u202e\n中文", "api_key": SECRET, "token": SECRET,
                      "headers": {"Authorization": SECRET}, "unexpected": SECRET, "path": "owned.txt"})
    granted = json.dumps({"text": "private-approved", "password": SECRET, "path": "reviewed.txt"})
    result = json.dumps({"content": "private-response", "credential": SECRET,
                         "message": "Bearer " + SECRET, "text": "sk-test-" + SECRET,
                         "items": [{"name": "Authorization", "value": SECRET}],
                         "args": ["--password", SECRET]})
    with f.sql() as db:
        for i, stage in enumerate(("committed", "denied", "unknown", "committed", "committed", "committed")):
            grant = BASE + 50 + i if i < 2 else None
            if grant:
                db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,allowed,status,started,decided,ended)"
                           " VALUES(?,?,'write_file',?,?,?,?,1,2,3)", (grant, CHAT, granted, h.sha(granted),
                           i == 0, "expired" if i == 0 else "denied"))
            db.execute("INSERT INTO tool_records(id,chat,run,proposal,call_id,name,arguments,result,result_sequence,"
                       "stage,outcome,grant_id,historical) VALUES(?,?,?,?,?,'write_file',?,?,?,?,?,?,1)",
                       (BASE+i, CHAT, "b"*64, 1+2*i, "private-call"+str(i),
                        json.dumps({"path": ".env", "text": SECRET}) if i == 4 else raw,
                        (result, "private-response", None, "Authorization: Basic "+SECRET, SECRET,
                         json.dumps({"text": "é"*36000 + SECRET}))[i],
                        2+2*i if i != 2 else None, stage, ("completed", "denied", None, "completed",
                                                          "completed", "completed")[i], grant))
        return db.execute("SELECT * FROM tool_records ORDER BY id").fetchall()


def verify(f):
    with f.writer():
        f.chat(CHAT, "other")
        initial = seed(f)
        default = f.call(*CMD[:-1])
        assert default["grantAllowed"] and not default["unknownEffect"]
        assert "arguments" not in default and "result" not in default
        f.call(*CMD, body=b"show\n", code=64)
        f.call("--stdin", *CMD, body=b"show\n", code=64)
        f.call(*CMD[:-1], "raw", code=64)
        display, out = foreground(f, *CMD)
        assert b"Original arguments" in display and b"Approved arguments" in display and b"Recorded result" in display
        assert all(word in display for word in HIDDEN[1:]) and b"redacted" in display
        assert b"\x1b" not in display and "\u202e".encode() not in display and "中文".encode() in display
        assert out == default
        print("PASS foreground-only original, approved and result, ordinary projection on stdout, bounded redaction")
        foreground(f, *CMD, code=1, response=b"show more\n")
        foreground(f, *CMD, code=1, response=b"\n")
        foreground(f, "history-tool", "other", BASE, "review", code=1, prompt=False)
        f.terminal(*CMD, reply=b"", code=64, prompt=False)
        denied, denied_out = foreground(f, "history-tool", CHAT, BASE+1, "review")
        assert b"Submitted arguments" in denied and b"Approved arguments" not in denied
        assert b"private-approved" in denied and b"private-response" in denied and not denied_out["grantAllowed"]
        unknown, unknown_out = foreground(f, "history-tool", CHAT, BASE+2, "review")
        assert b"Unknown effect" in unknown and b"No committed result" in unknown and unknown_out["unknownEffect"]
        hidden, _ = foreground(f, "history-tool", CHAT, BASE+3, "review")
        assert b"redacted" in hidden
        sensitive, _ = foreground(f, "history-tool", CHAT, BASE+4, "review")
        assert b"redacted" in sensitive
        large, _ = foreground(f, "history-tool", CHAT, BASE+5, "review")
        assert b"omitted" in large and len(large) < 4096
        with f.sql() as db:
            assert db.execute("SELECT * FROM tool_records ORDER BY id").fetchall() == initial
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
        print("PASS denied vs approved, no invented results, unknown warning, nonforeground, refusal and zero writes")

        def replace():
            with f.sql() as db:
                db.execute("UPDATE tool_records SET result='changed' WHERE id=?", (BASE,))

        foreground(f, *CMD, during=replace, code=69)
        with f.sql() as db:
            db.execute("UPDATE grant_records SET args_hash='wrong' WHERE id=?", (BASE+50,))
        foreground(f, *CMD, code=1, prompt=False)
        print("PASS changed result or inconsistent grant fails closed without private display")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    with tempfile.TemporaryDirectory(prefix="q22-review-") as path:
        verify(h.Fixture(Path(path)))
