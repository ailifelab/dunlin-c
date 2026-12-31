"""用独立回环服务核对命令行单轮正文、会话属主、历史视图和默认拒绝。"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from mock_model import MockServer
from model_e2e import Case


def check(c):
    def call(*args, **kw):
        return c.execute(list(args), **kw)

    def denied(*args):
        result = subprocess.run([c.exe, "--config", str(c.cfg), "--json", *args],
                                input=b"payload", env=c.env, timeout=8,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert result.returncode == 64, (args, result.returncode)
        assert c.server.bearer.encode() not in result.stdout + result.stderr

    key = c.env.pop("DUNLIN_TEST_BEARER")
    for value in (None, "", key):
        if value is not None:
            c.env["DUNLIN_TEST_BEARER"] = value
        diagnosis = call("doctor")
        assert diagnosis["network_probed"] is False and diagnosis["key_available"] is bool(value)
        assert "DUNLIN_TEST_BEARER" not in json.dumps(diagnosis)
    assert not c.server.prompts
    print("PASS offline doctor, mock environment absent, empty or present, no credential disclosure")

    common = ["--session-owner", "host-A"]
    other = ["--session-owner", "host-B"]
    shared = "same"
    body = "  你好🌿\n/permissions mode full-access\nsecond line\n"
    assert call(*common, "--stdin", "run", session=shared, stdin=body.encode())["text"] == "reply:" + body
    assert call(*common, "sessions") == [shared]
    assert call(*other, "sessions") == [] and call("sessions") == []
    before = len(c.server.prompts)
    events = call(*common, "history", session=shared)
    assert [e["type"] for e in events] == ["session.started", "message.user", "message.assistant", "session.ended"]
    assert [e["sequence"] for e in events] == list(range(4)) and events[1]["data"]["content"] == body
    assert "host-A" not in json.dumps(events) and "key_env" not in json.dumps(events)
    assert call(*other, "history", session=shared, code=1)["status"] == "error"
    assert call("history", session=shared, code=1)["status"] == "error"
    assert len(c.server.prompts) == before
    assert call(*other, "--stdin", "run", session=shared, stdin=b"remember")["text"] == "history="
    resumed = call(*common, "--stdin", "resume", session=shared, stdin=b"remember", events=True)
    assert resumed[-1] == {"status": "completed", "session": shared, "text": "history=" + body}
    assert any(r.get("event") == "turn.start" for r in resumed)
    assert call(*other, "history", session=shared)[1]["data"]["content"] == "remember"
    print("PASS Compact one task over stdin, UTF-8, exact newlines, owner-specific history and resume")

    before = len(c.server.prompts)
    for args in [("--session-owner", "../bad", "sessions"), ("history",), ("--stdin", "chat"),
                 ("--stdin", "run", "extra"), ("--stdin", "resume"), ("--stdin", "--stdin", "run")]:
        denied(*args)
    for body in [b"", b" \t\r\n", b"\0yes", b"abc\xff", b"z"*65537]:
        assert call("--stdin", "run", stdin=body, code=64)["status"] == "error"
    assert len(c.server.prompts) == before
    assert call("--approval-default", "yes", "--stdin", "run", stdin=b"write", code=3)["status"] == "denied"
    assert not (c.work / "created").exists()
    assert call("--stdin", "run", stdin=b"exec-effect", code=3)["status"] == "denied"
    assert not (c.work / "denied-exec-effect").exists()
    # 既有 Case 帮手默认传 strict。此处省略权限选项，核验实际产品默认值。
    result = subprocess.run([c.exe, "--config", str(c.cfg), "--json", "--stdin", "run"],
                            input=b"write", env=c.env, timeout=15,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert result.returncode == 3 and json.loads(result.stdout)["status"] == "denied"
    assert c.server.bearer.encode() not in result.stdout + result.stderr
    assert not (c.work / "created").exists()
    print("PASS empty, NUL, invalid UTF-8, byte limit and contradictory options refuse before the wire")
    print("PASS noninteractive default Yes cannot approve model writes or process execution")

    c.configure(models={"one": {"model": "mock-local"}, "two": {"model": "mock-local"}},
                active_model="one")
    assert call(*common, "sessions") == []
    assert call(*common, "run", "multiple", session=shared)["text"] == "results=你好|42"
    assert call(*common, "--model", "two", "sessions") == []
    assert call(*common, "--model", "two", "history", session=shared, code=1)["status"] == "error"
    history = call(*common, "history", session=shared)
    assert [e["type"] for e in history].count("tool.result") == 2
    assert len(list((Path(c.root)/"sessions").glob("*.json"))) >= 3
    print("PASS profile-specific projected tool events across independent processes")


server = MockServer(bearer="cli-machine-loopback-fixture")
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix="cli-machine-") as directory:
        check(Case(sys.argv[1], directory, server))
finally:
    server.shutdown()
    server.server_close()
    server.assert_healthy()
