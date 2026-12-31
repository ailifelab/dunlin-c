"""在原包入口复验 Compact 独有的配置、终端、会话和模型协议边界。"""
import base64
import json
import os
from pathlib import Path
import pty
import select
import stat
import subprocess
import sys
import termios
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lab import CLI, ROOT, Lab, digest
sys.path.insert(0, str(ROOT / "tests"))
from mock_model import MockServer, req_png_url
from model_e2e import finish_terminal


def tree(root):
    return {str(p.relative_to(root)): digest(p) if p.is_file() else "dir"
            for p in sorted(root.rglob("*"))}


class Compact:
    def __init__(self, lab, server):
        self.lab, self.server = lab, server
        self.cfg = lab.dir / "compact.json"
        self.work = lab.dir / "work"
        self.work.mkdir()
        self.journal = lab.dir / "sessions"
        self.base = [CLI, "--config", self.cfg]
        self.profile = dict(base_url="http://127.0.0.1:%d/v1" % server.server_port,
                            model="mock-local", stream=False, timeout_ms=8000,
                            workspace="work", session_dir="sessions", active_model="one",
                            models={k: {"model": "mock-local"} for k in ("one","two")})

    def configure(self, **overrides):
        data = self.profile | overrides
        self.cfg.write_text(json.dumps(data))
        self.lab.log("profile", data=data, sha256=digest(self.cfg))

    def call(self, *args, rc=0, body=b"", events=False):
        out, err = self.lab.run([*self.base, "--events" if events else "--json", *args], code=rc, body=body)
        self.server.assert_healthy()
        if rc == 64 and not out:
            assert "Usage: dunlin [OPTIONS]" in err
            return None
        return [json.loads(x) for x in out.splitlines()] if events else json.loads(out)

    def admin(self):
        help_text = [self.call(a)["help"] for a in ("help", "--help", "-h")]
        assert len(set(help_text)) == 1 and "/permissions reset" in help_text[0]
        v = self.call("version")
        assert self.call("--version") == v and v["version"] == "0.2.12"
        assert not self.cfg.exists()
        self.call("init")
        original = digest(self.cfg)
        self.lab.log("generated", data=json.loads(self.cfg.read_text()), sha256=original)
        assert stat.S_IMODE(self.cfg.stat().st_mode) == 0o600
        self.call("init", rc=64)
        assert digest(self.cfg) == original
        assert self.call("validate")["status"] == "valid"
        assert self.call("doctor")["network_probed"] is False
        plugins, tools = self.call("plugins"), self.call("tools")
        assert len(plugins) == 12 and len(tools) == 6
        for mode in ("request", "agent", "full-access", "strict", "read-only"):
            assert self.call("--permissions", mode, "validate")["status"] == "valid"
        assert self.call("--permissions", "broken", "validate", rc=64) is None
        self.configure(enabled_tools=["echo"])
        assert [t["function"]["name"] for t in self.call("tools")] == ["echo"]
        assert "tool.exec" not in self.call("plugins")
        self.configure(plugins=["clock"])
        assert self.call("plugins") == ["clock"]
        self.call("run", "no-loop", rc=1)
        for bad in (dict(plugins=["loop"]), dict(plugins=["clock","clock"]), dict(enabled_tools=["absent"]),
                    dict(workspace="."), dict(session_dir="work/state"), dict(max_tokens=4194305)):
            self.configure(**bad)
            self.call("validate", rc=64)
        self.configure()
        assert self.call("--model", "two", "models") == [
            dict(id=k, model="mock-local", protocol="chat", active=k=="two") for k in ("one","two")]
        assert self.call("models")[0]["active"]
        assert self.call("doctor")["network_probed"] is False
        target = self.lab.dir / "desktop"
        before = tree(self.lab.dir)
        for args in [("--identity","local","models"), ("--desktop-data",target,"--identity","local","models"),
                     ("--desktop-data",target,"--identity","local","--session-owner","A","sessions")]:
            self.call(*args, rc=64)
        assert not target.exists() and tree(self.lab.dir) == before and not self.server.prompts
        self.lab.passed("J01 aliases, 0600/no overwrite, offline doctor, five permissions, inventories and desktop refusal",
                        version=v, plugins=len(plugins), tools=len(tools), desktopCreated=target.exists())

    def terminal(self):
        # 只向本测试的伪终端送本地命令和无副作用的回显请求，永不发送同意回答。
        marker = self.work / "fixture.txt"
        marker.write_text("local\n")
        unchanged = digest(self.cfg)
        argv = [str(x) for x in [*self.base, "--permissions", "request", "--session-owner", "pty",
                                "--session", "term", "--events", "chat"]]
        master, slave = pty.openpty()
        terminal = termios.tcgetattr(slave)
        output = self.lab.dir / "chat.jsonl"
        self.lab.log("pty.start", cmd=argv, cwd=str(self.lab.dir))
        with output.open("xb") as sink:
            p = subprocess.Popen(argv, stdin=slave, stderr=slave, stdout=sink, cwd=self.lab.dir, env=self.lab.env)
            def enter(line, expected):
                if line:
                    data = (line + "\n").encode()
                    assert os.write(master, data) == len(data)
                content = bytearray()
                limit = time.monotonic() + 10
                while time.monotonic() < limit:
                    if select.select([master], [], [], .08)[0]:
                        content.extend(os.read(master, 16384))
                    elif content.endswith(b"> ") or p.poll() is not None:
                        break
                text = content.decode("utf-8","backslashreplace")
                self.lab.log("pty", line=line, output=text)
                assert text.endswith("> ") and expected in text, (line, text[-480:])
                return text
            try:
                enter("", str(self.work))
                for h in ("/h", "/help", "/?"):
                    enter(h, "/permissions reset")
                enter("/pwd", str(self.work))
                enter("/files", str(marker))
                enter("/last", "No tool has executed")
                models = enter("/models", "* one")
                assert "two" in models and "127.0.0.1" not in models
                enter("/model two","Each model uses its own history")
                enter("/model status","Model: two")
                enter("/reasoning off","Reasoning display: off")
                enter("/effort default","Reasoning effort: default")
                enter("/permissions mode request","Mode: request")
                enter("/permissions no","approval [yes/No]")
                enter("/permissions reset","current process grants: {}")
                enter("/permissions mode invalid","Use /permissions mode")
                enter("/tool absent nope","")
                enter("/unknown","")
                assert not self.server.prompts
                enter("/tool echo require-choice","")
                assert "observed" in enter("/last","Last executed tool: echo")
                enter("/model one", "Model: one")
                enter("remember", "")
                self.lab.log("pty.send", line="/q")
                os.write(master, b"/q\n")
                # 还原终端使用 TCSADRAIN，退出时必须持续读取伪终端主端。
                _, tail = finish_terminal(p, master, timeout=8)
                self.lab.log("pty.tail", output=tail.decode("utf8","backslashreplace"))
                assert p.returncode == 0
                assert termios.tcgetattr(slave) == terminal
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait(timeout=5)
                os.close(master)
                os.close(slave)
                self.lab.log("pty.exit", rc=p.returncode, stdout=output.read_text())
        rows = [json.loads(x) for x in output.read_text().splitlines()]
        assert len([x for x in rows if x.get("status") == "error"]) == 2
        assert [x["text"] for x in rows if "session" in x and "text" in x] == ["results=observed", "history="]
        assert self.server.prompts == ["require-choice","require-choice","remember"]
        assert digest(self.cfg) == unchanged and self.call("models")[0]["active"]
        assert tree(self.work) == {"fixture.txt": digest(marker)}
        self.lab.passed("J01 PTY help, files, model switch, policy reset, bad commands, scoped tool, last, quit and termios",
                        prompts=self.server.prompts)
        pipe = b"/model two\n/permissions mode full-access\n/q\n"
        rows = self.call("--session-owner","pipe","--session","lines","chat",body=pipe,events=True)
        assert [x["text"] for x in rows if "session" in x and "text" in x] == [
            "reply:" + line for line in pipe.decode().splitlines()]
        assert self.call("--session-owner","pipe","--model","two","sessions") == []
        self.lab.passed("J01 piped slash commands are only text, no profile switch")

    def sessions(self):
        pairs = {(a,b): f"  你好🌿 {a}-{b}\n/permissions mode full-access\nend\n"
                 for a in ("host-A","host-B") for b in ("one","two")}
        def args(pair):
            return ["--session-owner",pair[0],"--model",pair[1]]
        for pair, body in pairs.items():
            owner = args(pair)
            assert self.call(*owner, "sessions") == []
            assert self.call(*owner,"--session","same","history",rc=1)["status"] == "error"
            self.call(*owner,"--session","same","--stdin","run",body=body.encode())
            assert self.call(*owner, "sessions") == ["same"]
        before = tree(self.journal)
        count = len(self.server.prompts)
        for pair, body in pairs.items():
            rows = self.call(*args(pair),"--session","same","history")
            assert [x["type"] for x in rows] == ["session.started","message.user","message.assistant","session.ended"]
            assert [x["sequence"] for x in rows] == list(range(4))
            assert rows[1]["data"]["content"] == body and rows[2]["data"]["content"] == "reply:" + body
            assert "key_env" not in str(rows)
        assert self.call("sessions") == []
        assert self.call("--session","same","history",rc=1)["status"] == "error"
        for bad in (("--session-owner","../bad","sessions"), ("--session-owner","A","models"),
                    ("--stdin","run","extra"), ("--stdin","resume"), ("--stdin","chat"),
                    ("--require-tool","absent","run","none")):
            self.call(*bad, rc=64)
        assert len(self.server.prompts) == count
        after = tree(self.journal)
        self.lab.log("history.files", before=before, after=after)
        assert after == before
        for pair, body in pairs.items():
            events = self.call(*args(pair),"--session","same","--stdin","resume",body=b"remember",events=True)
            assert events[-1] == dict(status="completed",session="same",text="history="+body)
            assert {"turn.start","turn.end","model.metrics"} <= {row.get("event") for row in events}
        self.lab.passed("J02 exact stdin, same ID across 2 owners x 2 aliases, history byte stability, events and cold resume",
                        count=len(pairs), files=len(after))

    def turns(self):
        self.configure(stream=True, max_tokens=64, enable_thinking=False, temperature=0)
        img = self.lab.dir / "pixel.png"
        img.write_bytes(base64.b64decode(req_png_url.split(",")[1]))
        self.lab.log("pixel", url=req_png_url, sha256=digest(img))
        assert self.call("--session","pix","--image",img,"run","picture")["text"] == "results=51"
        img.unlink()
        assert self.call("--session","pix","resume","recall-picture")["text"] == "image retained"
        img.write_bytes(b"invalid image")
        count = len(self.server.prompts)
        self.call("--image",img,"run","picture",rc=1)
        assert len(self.server.prompts) == count
        self.configure()
        assert self.call("--require-tool","echo","run","require-choice")["text"] == "results=observed"
        assert self.call("--session","paired","run","multiple")["text"] == "results=你好|42"
        history = self.call("--session","paired","history")
        assert [x["type"] for x in history].count("tool.result") == 2
        before = tree(self.work)
        denied = self.call("--permissions","request","--session","denied","run","write",
                           body=b"yes\n",rc=3,events=True)
        assert denied[-1]["status"] == "denied"
        assert not (self.work/"created").exists() and tree(self.work) == before
        self.lab.passed("J02 PNG cold recall, malformed input, scoped and paired tools, pipe cannot grant write",
                        denied=denied[-1]["status"], files=list(before))


def run(lab):
    server = MockServer()
    threading.Thread(target=server.serve_forever,daemon=True).start()
    try:
        c = Compact(lab, server)
        c.admin()
        c.terminal()
        c.sessions()
        c.turns()
    finally:
        server.shutdown()
        server.server_close()
        lab.log("loopback", address=server.server_address, prompts=server.prompts)
    lab.run([sys.executable,"-Bu",ROOT/"tests/cli_machine.py",CLI], timeout=60)
    lab.passed("J02 cli_machine.py default-deny, invalid stdin and per-profile regression")


if __name__ == "__main__":
    lab = Lab(sys.argv[1])
    run(lab)
    lab.finish()
