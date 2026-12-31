"""真实 CLI 重试期间中止自己的进程，不把旧失败当成当前恢复资格。"""
import json
import os
import pty
import signal
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from recovery import h


class Pause(h.Wire):
    def do_POST(self):
        peer = self.server
        query = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        peer.requests.append(query)
        assert not self.headers.get("Authorization")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if query.get("stream") else "application/json")
        self.send_header("Content-Length", "4096")
        self.end_headers()
        partial = h.enc(dict(choices=[dict(index=0, delta=dict(content="private-transient"), finish_reason=None)]))
        self.wfile.write(b"data: " + partial + b"\n\n" if query.get("stream") else partial[:-1])
        self.wfile.flush()
        peer.started.set()
        peer.release.wait(timeout=12)
        self.close_connection = True


def stopped(f, owner):
    chat = "cold"
    with h.loopback(f, chat) as peer:
        initial = h.failed_turn(f, peer, chat, "failure")
        peer.started, peer.release = threading.Event(), threading.Event()
        peer.RequestHandlerClass = Pause
        master, slave = pty.openpty()
        try:
            cmd = f.command(("--terminal-approval", "--revision", 1, "recovery-retry", chat, initial), "local")
            with subprocess.Popen(cmd, stdin=slave, stderr=slave, stdout=subprocess.PIPE, cwd=f.base, env=f.env) as child:
                try:
                    h.await_prompt(child, master, b"Type retry to confirm [cancel]")
                    os.write(master, b"retry\n")
                    assert peer.started.wait(timeout=8) and len(peer.requests) == 2
                    state = f.call("recovery-inspect", chat)
                    run = state["run"]
                    assert state["active"] and not state["pending"] and run != initial
                    assert not any("resumeRun" in row for row in f.call("history-outcomes", chat)["items"])
                    child.kill()
                    assert child.wait(timeout=10) == -signal.SIGKILL
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait()
        finally:
            peer.release.set()
            os.close(master)
            os.close(slave)
        peer.RequestHandlerClass, peer.mode = h.Wire, "ok"
        assert f.call("recovery-inspect", chat) == state
        assert not any("resumeRun" in row for row in f.call("history-outcomes", chat)["items"])
        if owner:
            with f.writer():
                pass
        else:
            prepared = f.terminal("recovery-prepare", chat, run, reply=b"prepare\n")
            assert prepared["resumeRun"] == run and not prepared["waitingReview"]
        row, = f.call("history-outcomes", chat)["items"]
        print("PROBE owner startup", owner, "stream", peer.requests[-1].get("stream"), "fields", sorted(row))
        assert row.get("resumeRun") == run and "retryRun" not in row and "interruptionKind" not in row
        assert len(peer.requests) == 2 and f.call("recovery-inspect", chat) == state
        args = ("--revision", 1, "recovery-resume", chat, run)
        f.call(*args, body=b"resume\n", code=64)
        f.terminal(*args, reply=b"\n", code=1)
        assert len(peer.requests) == 2
        result = f.terminal(*args, reply=b"resume\n")
        assert result["status"] == "completed" and result["run"] == run and len(peer.requests) == 3
        assert peer.requests[-1]["messages"] == peer.requests[-2]["messages"]
        assert "private-transient" not in json.dumps(peer.requests)
        assert not f.call("history-tools", chat)["items"] and not list(f.work.iterdir())
        f.terminal(*args, reply=b"", code=1, prompt=False)
        assert len(peer.requests) == 3
        print("PASS cold model stop, one explicit request, no implicit retry, duplicate input, transient draft or tool")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    for start in sys.argv[3:] or ("owner", "prepare"):
        with tempfile.TemporaryDirectory(prefix="q22-cold-") as temp:
            stopped(h.Fixture(Path(temp)), start == "owner")
