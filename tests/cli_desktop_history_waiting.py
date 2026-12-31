"""只中止夹具自己发起并已等候审批的 CLI，检查重启后能否按原动作安全复审。"""
from pathlib import Path
import hashlib
import os
import pty
import signal
import subprocess
import sys
import tempfile

import cli_desktop_history as history


def interrupted(f, mode):
    chat = "waiting"
    with history.loopback(f, chat) as server:
        with f.writer():
            assert f.request("permissions.set", chat=chat, mode=mode)["mode"] == mode
        original = history.failed_turn(f, server, chat, "failure", "ask")
        server.mode = "write"
        args = ("--terminal-approval", "--revision", 1, "recovery-retry", chat, original)
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(f.command(args, "local"), stdin=slave, stderr=slave, stdout=subprocess.PIPE,
                                  cwd=f.base, env=f.env) as child:
                try:
                    prompt = history.await_prompt(child, master, b"Type retry to confirm [cancel]")
                    assert b"Individual review required" in prompt
                    os.write(master, b"retry\n")
                    pending = history.await_prompt(child, master, b"Type review to inspect this request. [deny]")
                    assert b"write_file" in pending and b"private-argument" not in pending
                    row, = f.call("history-tools", chat)["items"]
                    assert row["stage"] == "awaiting" and row["run"] != original
                    detail = f.call("history-tool", chat, row["id"])
                    assert detail["grantStatus"] == "awaiting" and not detail["grantAllowed"]
                    assert "started" not in row and "execution" not in detail and not list(f.work.iterdir())
                    # 此处仅终止本次 Popen 返回的进程，不能向进程组、服务或用户会话发送信号。
                    child.kill()
                    assert child.wait(timeout=10) == -signal.SIGKILL
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait(timeout=10)
        finally:
            os.close(slave)
            os.close(master)

        run = row["run"]
        assert len(server.requests) == 2
        with f.writer(), f.sql() as db:
            state = f.call("recovery-inspect", chat)
            tool = f.call("history-tool", chat, row["id"])
            offers = f.call("history-outcomes", chat)["items"]
            offered = any(item.get("resumeRun") == run for item in offers)
            print("PROBE", mode, "active", state["active"], "pending", state["pending"], "stage", tool["stage"],
                  "grant", tool.get("grantStatus"), "resume_offered", offered, flush=True)
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            assert db.execute("SELECT allowed,status FROM grant_records").fetchall() == [(0, "interrupted")]
            assert tool["run"] == run and tool["grantID"] == detail["grantID"] and "execution" not in tool
            assert not tool["grantAllowed"] and "started" not in tool
        assert state["run"] == run and state["active"]
        assert not any(item.get("retryRun") == run for item in offers)
        saved = history.frozen_record(f, chat, run)
        if offered:
            denied = f.terminal("--chat-permissions", "--revision", 1, "recovery-resume", chat, run,
                                reply=b"resume\n", code=1, decline=history.refuse_write(f, chat, run))
            assert "denied" in denied["text"]
            with f.writer(), f.sql() as db:
                assert db.execute("SELECT allowed,status FROM grant_records ORDER BY id").fetchall() == [
                    (0, "interrupted"), (0, "denied")]
            print("PASS interrupted proposal individually denied on resume", mode)
        else:
            for flags in ((), ("--chat-permissions",), ("--terminal-approval",)):
                for action in ("recovery-resume", "recovery-retry"):
                    f.terminal(*flags, "--revision", 1, action, chat, run, reply=b"", prompt=False, code=1)
            assert f.call("recovery-inspect", chat) == state
            assert f.call("history-tool", chat, row["id"]) == tool
            print("BLOCKED no service offer after interruption during approval", mode, "original retained")
        assert len(server.requests) == 2 and history.frozen_record(f, chat, run) == saved
        assert not list(f.work.iterdir()) and not f.call("receipt-list", chat)["items"]
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT count(*) FROM tool_records").fetchone() == (1,)
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            assert db.execute("SELECT count(*) FROM grant_records WHERE allowed<>0").fetchone() == (0,)
        print("PASS no model replay, file effects or grant after lost terminal", mode)


if __name__ == "__main__":
    print("Platform", sys.platform, os.uname().machine, sys.version.split()[0])
    for file in (history.cli, history.library, history.__file__, __file__):
        print(hashlib.sha256(Path(file).read_bytes()).hexdigest(), file)
    for permission in ("request", "agent", "full-access"):
        with tempfile.TemporaryDirectory(prefix="q21-history-wait-") as path:
            interrupted(history.Fixture(Path(path)), permission)
