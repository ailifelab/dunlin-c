"""真实终端走桌面通道。仅用本地模型夹具，任何可见审批均拒绝。"""
from contextlib import contextmanager
import http.server
import io
import json
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time
from cli_desktop_saved_permissions import Peer as FilePeer, prepare_chats
from cli_desktop_controls import cli, encode, running_owner


class Peer(FilePeer):
    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        body = json.loads(raw)
        last = body["messages"][-1]
        if last.get("content") in ("wait", "normal", "output", "/literal"):
            assert self.headers.get("Authorization") is None
            word = last["content"]
            self.server.calls.append(word)
            if word == "wait":
                self.server.started.set()
                assert self.server.release.wait(12)
            text = "responded " + word
            if word == "output":
                text += "界" * 6100 + "\033[2J\u202erender-end"
            msg = dict(role="assistant", content=text)
            if body.get("stream"):
                first = encode(dict(choices=[dict(index=0, delta=msg, finish_reason=None)]))
                last = encode(dict(choices=[dict(index=0, delta={}, finish_reason="stop")]))
                result = b"data: " + first + b"\n\ndata: " + last + b"\n\ndata: [DONE]\n\n"
            else:
                result = encode(dict(choices=[dict(index=0, message=msg, finish_reason="stop")]))
            try:
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
                self.send_header("Content-Length", str(len(result)))
                self.end_headers()
                self.wfile.write(result)
            except (BrokenPipeError, ConnectionResetError):
                assert word == "wait"
        else:
            old, self.rfile = self.rfile, io.BytesIO(raw)
            try:
                super().do_POST()
            finally:
                self.rfile = old


@contextmanager
def terminal(root, *args):
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "local", *args],
                              stdin=slave, stdout=slave, stderr=slave, cwd=root.parent) as p:
            def expect(marker=b"You> ", text=None, timeout=17):
                if text is not None:
                    os.write(master, text.encode() + b"\n")
                response = b""
                end = time.monotonic() + timeout
                while marker not in response:
                    readable = select.select([master], [], [], .12)[0]
                    assert time.monotonic() < end and (readable or p.poll() is None), (marker, p.poll(), response[-650:])
                    if readable:
                        response += os.read(master, 32768)
                    assert len(response) < 200000, response[-150:]
                return response
            try:
                yield p, expect
            finally:
                if p.poll() is None:
                    os.write(master, b"/quit\n")
                    try:
                        p.wait(timeout=7)
                    except subprocess.TimeoutExpired:
                        p.terminate()
                        try:
                            p.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            p.kill()
    finally:
        os.close(master)
        os.close(slave)


def exercise(base, peer, owner=running_owner):
    root, work, _, call = prepare_chats(base, peer)
    for opts in [(), ("--stdin",), ("--json",), ("--revision", "0"), ("--terminal-approval", "--ptc-only")]:
        call(*opts, "chat", "agent", code=64)
    with terminal(root, "chat", "agent") as (p, run):
        banner = run()
        assert b"agent (saved policy)" in banner and b"saved" in banner and b"proj" in banner, banner
        count = len(peer.calls)
        assert b"saved" in run(text="/status")
        assert b"No messages" in run(text="/history")
        assert b"No paused task" in run(text="/continue")
        assert len(peer.calls) == count
        # 复用 FilePeer 的 write 指令，实际下发的工具仍由同一处夹具生成。
        output = run(text="write foreground.txt")
        assert b"Dunlin> end" in output and b"Allow" not in output, output
        assert (work / "foreground.txt").read_text() == "test-owned"
        assert call("permissions", "agent")["mode"] == "agent"
        count = len(peer.calls)
        assert b"Dunlin> end" in run(text="/last")
        assert b"foreground.txt" in run(text="/history")
        assert len(peer.calls) == count
        assert b"responded /literal" in run(text="//literal")
        output = run(text="output")
        assert output.count("界".encode()) == 6100 and b"\\x1b[2J\\u202erender-end" in output, output[-350:]
        assert b"\033" not in output
        run(b"Ctrl-C to cancel", text="wait")
        assert peer.started.wait(timeout=10)
        p.send_signal(signal.SIGINT)
        try:
            run(b"Cancellation requested.", timeout=6)
        finally:
            peer.release.set()
        output = run()
        assert b"cancelled" in output, output
        output = run(text="normal")
        assert b"responded normal" in output, output
    assert p.returncode == 0 and not (root / "command-server.json").exists()
    print("PASS temporary owner, repeated turns, paged UTF-8, safe rendering, cancellation then next turn and release")
    with owner(base, root):
        for mode, prefix in [("request", []), ("agent", ["--terminal-approval"])]:
            name = mode + "-denied.txt"
            with terminal(root, *prefix, "chat", mode) as (p, run):
                banner = run()
                assert (b"review each call" if prefix else b"saved policy") in banner
                output = run(b"[y/N]", "write " + name)
                assert name.encode() in output and not (work / name).exists()
                output = run(text="n")
                assert b"declined in terminal" in output and b"denied" in output, output
                assert not (work / name).exists()
                assert b"responded normal" in run(text="normal")
            assert p.returncode == 0 and (root / "command-server.json").is_file()
        with terminal(root, "chat", "agent") as (p, run):
            run()
            assert b"foreground.txt" in run(text="/history")
            output = run(text="write online.txt")
            assert b"Dunlin> end" in output and b"Allow" not in output, output
        assert call("permissions", "agent")["mode"] == "agent"
        assert (work / "online.txt").read_text() == "test-owned"
    assert peer.calls.count("wait") == 1 and peer.calls.count("normal") == 3, peer.calls
    assert {p.name for p in work.iterdir()} == {"source.txt", "foreground.txt", "online.txt"}
    print("PASS connected owner left running, forced and policy review denied, shared history, no duplicate requests")


if __name__ == "__main__":
    # 独立运行的断言匹配英文终端文本。供多语言测试导入时由调用者选择语言。
    if sys.platform == "darwin":
        os.environ["DUNLIN_LANGUAGE"] = "en"
    with tempfile.TemporaryDirectory(prefix="dl-dialog-") as tmp:
        with http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
            server.calls = []
            server.started, server.release = threading.Event(), threading.Event()
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                exercise(Path(tmp).resolve(), server)
            finally:
                server.release.set()
                server.shutdown()
