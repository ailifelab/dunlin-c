"""macOS 自动 Goal 的断流续跑。仅回环 Responses 服务、隔离目录和固定动作。"""
from contextlib import closing
import hashlib
import http.server
import json
import os
from pathlib import Path
import socket
import struct
import sys
import threading
import time
import traceback

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal_round import drive
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks
from desktop_skill_draft_management import SDK, wire

GOAL = "Verify the owned index and create one receipt only. Finish all three checklist items."
WRITE = dict(path="receipt.txt", text="checked once\n", expected_sha256="new")
FINAL = "The index was checked and one receipt was created."


def checklist(done):
    return dict(todos=[dict(content=item, status="completed" if done else "pending" if i else "in_progress")
                       for i, item in enumerate(("Index", "Check entry", "Summarize"))])


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            self.respond()
        except Exception:
            self.server.errors.append(traceback.format_exc())
            self.send_error(400)

    def respond(self):
        peer = self.server
        body = self.rfile.read(int(self.headers["Content-Length"]))
        req = json.loads(body)
        assert self.path == "/v1/responses" and not self.headers.get("Authorization")
        assert req["stream"] and req["model"] == "owned" and GOAL in body.decode()
        assert {"todo_write", "write_file", "update_goal"} <= {t["name"] for t in req["tools"]}
        i = len(peer.requests)
        peer.requests.append(dict(sha256=hashlib.sha256(body).hexdigest(), size=len(body),
            receipts=[r["call_id"] for r in req["input"] if r.get("type") == "function_call_output"]))
        if i == 2 or (i > 2 and peer.case == "exhausted"):
            # 先完整收取主体，随后直接关闭套接字以产生 TCP RST，避免优雅关闭变成 curl 52。
            time.sleep(.407)
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            self.close_connection = True
            self.rfile.close()
            self.connection.close()
            return
        if i == 5:
            item = dict(type="message", id="m5", role="assistant", status="completed",
                        content=[dict(type="output_text", text=FINAL, annotations=[])])
        else:
            name, args = {0: ("todo_write", checklist(False)), 1: ("write_file", WRITE),
                          3: ("todo_write", checklist(True)), 4: ("update_goal", dict(action="complete",
                              goal_id=peer.goal["id"], revision=peer.goal["revision"]))}[i]
            item = dict(type="function_call", id=f"i{i}", call_id=f"c{i}", status="completed",
                        name=name, arguments=json.dumps(args))
        frame = dict(type="response.completed", response=dict(id=f"r{i}", status="completed", output=[item]))
        raw = b"data: " + wire(frame) + b"\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def exercise(sdk, path, peer, case):
    work, state = path / "work", path / "state"
    work.mkdir(mode=0o700, parents=True)
    state.mkdir(mode=0o700)
    peer.case, peer.errors, peer.requests = case, [], []
    approvals, retries = [], []

    @APPROVE
    def approve(_, name, args):
        approvals.append((name.decode(), json.loads(args)))
        return int(approvals == [("write_file", WRITE)])

    @EVENT
    def observe(_, name, payload):
        if name == b"model.retry.scheduled":
            retries.append(payload.decode())

    cfg = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="responses", model="owned",
               stream=True, desktop_tools="ask", desktop_auth="none", desktop_file_profile="dsh-rc3",
               max_tokens=2048, task_timeout_ms=30000, tool_timeout_ms=2000)
    if case == "off":
        cfg["desktop_retry_policy"] = "off"
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        assert sdk.lib.dc_add_chat(db, b"job", b"Owned", os.fsencode(work))
        sdk.get(db, "permissions.set", chat="job", mode="request")
        peer.goal = sdk.get(db, "goal.create", chat="job", objective=GOAL, maxGoalRounds=4)
        result = drive(sdk, db, "job", cfg, peer.goal, Hooks(None, observe, approve, CANCEL()))
        goal = sdk.get(db, "goal.get", chat="job")
        history = sdk.get(db, "goal.rounds", chat="job")
    finally:
        sdk.lib.dc_close(db)
    with closing(isolated_sqlite.connect(state / "conversations.sqlite")) as sql:
        tools = sql.execute("SELECT name,stage,outcome FROM tool_records ORDER BY id").fetchall()
        writes, = sql.execute("SELECT count(*) FROM file_operations WHERE state='applied'").fetchone()
        messages = json.loads(sql.execute("SELECT state FROM chats WHERE id='job'").fetchone()[0])["messages"]
    with closing(isolated_sqlite.connect(state / "trajectory.sqlite")) as sql:
        facts = [json.loads(row[0]) for row in sql.execute(
            "SELECT body FROM events WHERE kind='model.transport' ORDER BY id")]
    file = work / WRITE["path"]
    return dict(case=case, requests=peer.requests, errors=peer.errors, retries=retries, result=result,
                phase=goal["phase"], activation=goal["activation"], rounds=history, transports=facts,
                tools=tools, writes=writes, approvals=approvals, receipt=file.read_text() if file.exists() else None,
                markers=[m["_dunlin_goal_round"] for m in messages if "_dunlin_goal_round" in m],
                checklist=json.loads(messages[1]["tool_calls"][0]["function"]["arguments"]))


def check(row):
    assert not row["errors"], row["errors"]
    assert row["checklist"] == checklist(False)
    assert row["writes"] == 1 and row["receipt"] == WRITE["text"]
    assert row["approvals"] == [("write_file", WRITE)]
    assert len(row["rounds"]) == len(row["markers"]) == 1 and row["markers"][0]["round"] == 1
    assert row["activation"] == "disarmed" and "retryRun" not in row["result"]
    requests, transports = row["requests"], row["transports"]
    assert len(requests) == len(transports) and requests[2]["receipts"] == ["c0", "c1"]
    case = row["case"]
    n = {"default": 1, "off": 0, "exhausted": 2}[case]
    assert all(f["curlCode"] == 56 and f["receivedBytes"] == f["httpStatus"] == 0
               and f["uploadedBytes"] > 0 for f in transports[2:3 + (n if case == "exhausted" else 0)])
    assert len(row["retries"]) == n, row["retries"]
    assert requests[2:3+n] == [requests[2]] * (n+1)
    names = ["todo_write", "write_file"]
    if case == "default":
        assert len(requests) == 6 and row["result"]["status"] == "completed"
        assert row["phase"] == "complete" and row["rounds"][0]["reason"] == "goal_complete"
        names += ["todo_write", "update_goal"]
    else:
        assert len(requests) == 3+n and row["result"]["status"] == "failed"
        assert row["phase"] == "active" and row["rounds"][0]["status"] == "failed"
    assert row["tools"] == [(name, "committed", "completed") for name in names]


def main():
    assert sys.platform == "darwin" and __debug__
    library, root = [Path(x).resolve() for x in sys.argv[1:]]
    assert Path("build").resolve() in root.parents
    root.mkdir(mode=0o700)
    home = root / "home"
    home.mkdir(mode=0o700)
    os.environ.update(HOME=str(home), TMPDIR=str(home))
    sdk = SDK(library)
    failed = False
    with http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            for case in ("default", "off", "exhausted"):
                row = dict(case=case)
                try:
                    row = exercise(sdk, root / case, server, case)
                    check(row)
                    row["status"] = "pass"
                except Exception:
                    row.update(status="fail", failure=traceback.format_exc(), errors=server.errors)
                    failed = True
                (root / (case+".json")).write_text(json.dumps(row, ensure_ascii=False, indent=2)+"\n")
                print(case, row["status"], row.get("result", {}).get("status"), len(row.get("retries", [])),
                      [f["curlCode"] for f in row.get("transports", [])], row.get("failure", ""), row["errors"], flush=True)
        finally:
            server.shutdown()
            thread.join()
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
