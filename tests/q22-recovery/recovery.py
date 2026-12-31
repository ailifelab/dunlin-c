"""在隔离夹具中切断未作决定的终端，严格核对恢复前后的服务证据。"""
import hashlib
import json
import os
import pty
import signal
import subprocess
import sys
import tempfile
from pathlib import Path
from contextlib import contextmanager

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cli_desktop_history as h


@contextmanager
def waiting(f, mode="agent", tool="write"):
    chat = "waiting"
    with h.loopback(f, chat) as peer:
        with f.writer():
            assert f.request("permissions.set", chat=chat, mode=mode)["mode"] == mode
        original = h.failed_turn(f, peer, chat, "failure", "ask")
        peer.mode = tool
        args = ("--terminal-approval", "--revision", 1, "recovery-retry", chat, original)
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(f.command(args, "local"), stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE, cwd=f.base, env=f.env) as child:
                try:
                    prompt = h.await_prompt(child, master, b"Type retry to confirm [cancel]")
                    assert b"Individual review required" in prompt
                    os.write(master, b"retry\n")
                    approval = h.await_prompt(child, master, b"Type review to inspect this request. [deny]")
                    assert b"write_file" in approval and b"private-argument" not in approval
                    row = f.call("history-tools", chat)["items"][0]
                    assert row["stage"] == "awaiting" and "started" not in row
                    with f.sql() as db:
                        assert db.execute("SELECT status,allowed,decided FROM grant_records").fetchall() == [
                            ("awaiting", 0, None)]
                    child.kill()
                    assert child.wait(timeout=10) == -signal.SIGKILL
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait()
        finally:
            os.close(slave)
            os.close(master)
        assert len(peer.requests) == 2
        yield chat, row["run"], row["id"], peer
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            assert db.execute("SELECT count(*) FROM grant_records WHERE allowed<>0").fetchone() == (0,)
        assert not list(f.work.iterdir()) and len(peer.requests) == 2


def probe(f):
    with waiting(f) as (chat, run, record, peer):
        before = f.call("history-outcomes", chat)["items"]
        with f.sql() as db:
            print("PROBE original runs", db.execute("SELECT status,finished IS NULL FROM run_records").fetchall())
            state = json.loads(db.execute("SELECT state FROM chats WHERE id=?", (chat,)).fetchone()[0])
            print("PROBE state keys", sorted(state.keys()), "roles", [m["role"] for m in state["messages"]])
        with f.writer(), f.sql() as db:
            tool, args, digest, *facts = db.execute(
                "SELECT t.arguments,g.args,g.args_hash,t.stage,t.wait_ms,t.started,t.historical,g.status,"
                "g.allowed,g.decided,g.wait_ms,g.ended IS NOT NULL FROM tool_records t "
                "JOIN grant_records g ON g.id=t.grant_id WHERE t.id=?", (record,)).fetchone()
            print("PROBE arguments", "exact", tool == args, "semantic", json.loads(tool) == json.loads(args),
                  "hash", h.sha(args) == digest, "fields", sorted(json.loads(args).keys()), "facts", facts)
            offers = f.call("history-outcomes", chat)["items"]
            print("PROBE service items", [sorted(item.keys()) for item in offers])
            for table in ("macos_interrupted_reviews", "desktop_model_requests", "desktop_interrupted_tool_runs",
                          "grant_decision_audit", "tool_execution_facts", "macos_dispatch_admissions", "ptc_calls"):
                if db.execute("SELECT 1 FROM sqlite_master WHERE name=?", (table,)).fetchone():
                    print("PROBE", table, db.execute("SELECT count(*) FROM " + table).fetchone()[0])
            if hasattr(h.sdk, "dc_recovery_unstarted"):
                proof = h.sdk.dc_recovery_unstarted
                proof.argtypes, proof.restype = [h.P, h.C.c_int64], h.I
                print("PROBE unstarted", proof(f.db, record))
            ready = [r for r in offers if r.get("resumeRun") == run]
            print("PROBE offer before exclusive startup", len(before), "after startup", len(ready))
            assert len(ready) == 1 and ready[0]["interruptionKind"] == "tool_batch"
        assert f.call("history-tool", chat, record)["grantAllowed"] is False
        print("PASS interrupted undecided grant is eligible for a fresh decision")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    for file in (h.cli, h.library, __file__):
        print(hashlib.sha256(Path(file).read_bytes()).hexdigest(), file)
    with tempfile.TemporaryDirectory(prefix="q22-verify-") as path:
        probe(h.Fixture(Path(path)))
