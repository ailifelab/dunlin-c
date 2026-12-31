"""本机签名 Command 的单次授权目标跨压缩续接，合成服务仅监听回环。"""
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading

from cli_desktop_plans import Suite, YES, rev, sdk, encode

assert sys.platform == "darwin" and __debug__
GOAL = "LANTERN-781: inspect verified entries, preserve numbering, never publish."
SUMMARY = "LANTERN-781: verified first items. Preserve numbering, never publish. Continue inspection."


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            self.respond()
        except Exception as exc:
            self.server.failures.append(repr(exc))
            self.send_error(400)

    def respond(self):
        peer = self.server
        wire = self.rfile.read(int(self.headers["Content-Length"]))
        request = json.loads(wire)
        assert self.path == "/v1/responses" and not self.headers.get("Authorization")
        assert request["model"] == "owned" and request.get("input")
        n = len(peer.requests)
        is_main = bool(request.get("tools"))
        peer.requests.append((is_main, len(wire)))
        text, used = None, 1024
        if not is_main:
            assert peer.main == 6 and request.get("max_output_tokens") == 1024, list(request)
            text = SUMMARY
        else:
            assert GOAL in wire.decode()
            assert {"get_goal", "update_goal"} <= {t["name"] for t in request["tools"]}
            peer.main += 1
            step = peer.main
            if step == 6:
                used = 52500
            if step == 7:
                assert SUMMARY in wire.decode()
            if step <= 7:
                name, args = "get_goal", {}
            else:
                result = [json.loads(i["output"]) for i in request["input"]
                          if i.get("type") == "function_call_output"][-1]["goal"]
                assert result["id"] == peer.goal and result["phase"] == "active"
                if step == 8:
                    name = "update_goal"
                    args = dict(goal_id=peer.goal, revision=result["revision"], action="complete")
                else:
                    assert step == 9 and result["completionPending"] is True
                    text = "All entries checked. Numbering retained. No publication."
        if text:
            items = [dict(id=f"m{n}", type="message", role="assistant", status="completed",
                          content=[dict(type="output_text", text=text, annotations=[])])]
        else:
            items = [dict(type="reasoning", id=f"r{n}", summary=[], encrypted_content=f"opaque{n}"+"A"*4096),
                     dict(type="function_call", id=f"i{n}", call_id=f"c{n}", status="completed",
                          name=name, arguments=json.dumps(args))]
        result = dict(id=f"resp{n}", status="completed", output=items,
                      usage=dict(input_tokens=used, output_tokens=24, total_tokens=used+24))
        body = encode(result)
        if request.get("stream"):
            body = b"data: " + encode(dict(type="response.completed", response=result)) + b"\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def verify(s, peer):
    peer.requests, peer.failures, peer.main = [], [], 0
    route = dict(endpoint=f"http://127.0.0.1:{peer.server_port}/v1", authentication="none",
                 protocolName="responses")
    provider = dict(route, id="provider", name="Fixture", routeID="fixture")
    profile = dict(route, id="profile", providerID="provider", name="Local", model="owned",
                   maxOutput=2048, contextLimit=65536, contextBudget=65536, maxRounds=16)
    with s.owner() as store:
        s.ask(store, "config.save", chat=None, revision=0, providers=[provider], models=[profile])
        assert sdk.dc_add_chat(store, b"qa", b"qa", os.fsencode(s.work))
        s.ask(store, "chats.update", chat=None, id="qa", field="model", value="profile")
    (s.root / "settings.json").write_bytes(encode(dict(
        profileID="profile", theme="system", showReasoning=False,
        context=dict(strategy="semantic", automatic=True, threshold=.65, retainTurns=2, summaryOutput=1024))))
    peer.goal = s.cmd("--stdin", "goal-create", "qa", "3", stdin=GOAL.encode())["goal"]["id"]
    try:
        result = s.cmd(*rev(1), "goal-run", "qa", peer.goal, tty=YES)
    finally:
        print("main/bytes", peer.requests, "failures", peer.failures)
    assert not peer.failures and peer.main == 9 and len(peer.requests) == 10
    assert result["roundsRun"] == 2 and result["stop"] == "goal_complete"
    history = s.cmd("goal-history", "qa")
    assert history["goal"]["phase"] == "complete" and history["goal"]["id"] == peer.goal
    assert [(r["round"], r["status"], r["reason"]) for r in history["rounds"]] == [
        (2, "completed", "goal_complete"), (1, "completed", "context_boundary")]
    with sqlite3.connect(f"file:{s.root}/conversations.sqlite?mode=ro", uri=True) as db:
        record, = db.execute("SELECT status,before_bytes,after_bytes,summary FROM compaction_records WHERE chat='qa'")
        assert record[0] == "committed" and record[1] > record[2] and SUMMARY in record[3]
        print("compaction bytes", *record[1:3])
    print("PASS signed Command, one activation, 2 rounds, semantic summary carried forward, "
          "goal complete only after final receipt, cold history")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="command-context-") as base:
        with http.server.HTTPServer(("127.0.0.1", 0), Peer) as peer:
            worker = threading.Thread(target=peer.serve_forever, daemon=True)
            worker.start()
            try:
                verify(Suite(Path(base).resolve()), peer)
            finally:
                peer.shutdown()
                worker.join()
