"""固定回环应答。检查重试后流中断、回执失配、重新续接与 HTTP 次数。"""
from recovery import h
from pathlib import Path
import json
import os
import sys
import tempfile

PARTIAL = "private-uncommitted-delta"
READ = "private-read-marker"
CHAT = "stream"


class Wire(h.Wire):
    def do_POST(self):
        peer = self.server
        if peer.mode not in ("fixture", "partial"):
            return super().do_POST()
        query = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert query["stream"] is True and not self.headers.get("Authorization")
        peer.requests.append(query)
        if peer.mode == "fixture":
            delta = dict(tool_calls=[dict(index=0, id="owned-read", type="function",
                         function=dict(name="read_file", arguments='{"path":"owned.txt"}'))])
            finish, peer.mode = "tool_calls", "partial"
        else:
            delta, finish = dict(content=PARTIAL), None
        body = b"data: " + h.enc(dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])) + b"\n\n"
        if finish:
            body += b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body) + (0 if finish or peer.clean else 100)))
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()
        self.close_connection = True


def direct(f, cfg):
    return h.unpack(h.sdk.dc_run_message_with_secret(f.db, CHAT.encode(), h.enc(cfg), None,
                                                      None, b"", None, None))


def verify(f, retry, clean):
    (f.work / "owned.txt").write_text(READ)
    with h.loopback(f, CHAT) as peer:
        peer.RequestHandlerClass = Wire
        peer.clean = clean
        previous = h.failed_turn(f, peer, CHAT, "failure", "readOnly") if retry else None
        peer.mode = "fixture"
        with f.writer():
            cfg = f.request("config.model", id="m", revision=1)
            cfg.update(stream=True, desktop_tools="readOnly")
            if retry:
                turn = h.sdk.dc_retry_chat_turn
                turn.argtypes, turn.restype = [h.P, h.S, h.S, h.S, h.P, h.S], h.P
                response = h.unpack(turn(f.db, CHAT.encode(), h.enc(cfg), previous.encode(), None, b""))
            else:
                response = h.unpack(h.sdk.dc_run_message_with_secret(f.db, CHAT.encode(), h.enc(cfg),
                                  b"private-message", None, b"", None, h.C.byref(h.I())))
        print("PROBE retry", retry, "clean_eof", clean, "status", response["status"], "requests", len(peer.requests))
        assert response["status"] == "failed" and len(peer.requests) == 2 + int(retry)
        state = f.call("recovery-inspect", CHAT)
        item, = f.call("history-tools", CHAT)["items"]
        assert item["stage"] == "committed" and item["name"] == "read_file"
        assert item["run"] != previous and item["run"] == state["run"] and state["active"]
        assert READ in peer.requests[-1]["messages"][-1]["content"]
        offers = f.call("history-outcomes", CHAT)["items"]
        print("PROBE offer fields", [sorted(row) for row in offers])
        assert len(offers) == 1 and offers[0].get("resumeRun") == item["run"]
        assert offers[0]["through"] == item["resultSequence"] and "retryRun" not in offers[0]
        assert PARTIAL not in json.dumps(peer.requests)
        with f.writer(), f.sql() as db:
            saved, = db.execute("SELECT result FROM tool_records").fetchone()
            assert READ in saved
            db.execute("UPDATE tool_records SET result='other-read'")
        blocked, = f.call("history-outcomes", CHAT)["items"]
        print("PROBE mismatched result", blocked.get("retryBlocked"), "resume_offered", "resumeRun" in blocked)
        assert blocked.get("retryBlocked") == "tool_receipts" and "resumeRun" not in blocked
        args = ("--revision", 1, "recovery-resume", CHAT, item["run"])
        f.terminal(*args, prompt=False, reply=b"", code=1)
        peer.mode = "ok"
        with f.writer():
            assert direct(f, cfg)["status"] == "busy"
        assert f.call("recovery-inspect", CHAT) == state
        assert len(peer.requests) == 2 + int(retry)
        with f.writer(), f.sql() as db:
            db.execute("UPDATE tool_records SET result=?", (saved,))
        assert f.call("history-outcomes", CHAT)["items"] == offers
        result = f.terminal(*args, reply=b"resume\n")
        assert result["status"] == "completed" and result["run"] == item["run"]
        assert len(peer.requests) == 3 + int(retry)
        assert peer.requests[-1]["messages"] == peer.requests[-2]["messages"]
        assert f.call("history-tools", CHAT)["items"] == [item]
        f.terminal(*args, prompt=False, reply=b"", code=1)
        assert len(peer.requests) == 3 + int(retry)
        assert (f.work / "owned.txt").read_text() == READ and not f.call("receipt-list", CHAT)["items"]
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        print("PASS only one explicit model request after transport loss, no incomplete delta, tool replay or grant")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    for name in sys.argv[3:] or ("retry", "stream"):
        for clean_eof in (True, False):
            with tempfile.TemporaryDirectory(prefix="q22-stream-") as path:
                verify(h.Fixture(Path(path)), name == "retry", clean_eof)
