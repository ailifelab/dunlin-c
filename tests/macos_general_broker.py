"""通过真实签名宿主验证普通命令的发现、审批和执行。"""
import json
import os
import subprocess
import sys
import tarfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from desktop_fixture_sqlite import isolated_sqlite as sqlite3
from desktop_skill_draft_management import SDK, wire

root, library, host, report = map(Path, sys.argv[1:])
sdk = SDK(library)
rows = []


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert not request["messages"][0]["content"].startswith("DUNLIN_AUTHORIZATION_REVIEW_V2")
        assert any(t["function"]["name"] == "host_exec" for t in request["tools"])
        results = [m for m in request["messages"] if m["role"] == "tool"]
        name = None
        if not results:
            name, args = "host_exec", self.server.action
        else:
            try:
                last = json.loads(results[-1]["content"])
            except ValueError:
                last = {}
            prior = request["messages"][-2]["tool_calls"][0]["function"]["name"]
            if prior == "host_exec" and last.get("state") == "submitted":
                self.server.job = last["job_id"]
                name, args = "job_status", dict(job_id=self.server.job)
            elif prior == "job_status":
                if last["state"] in ("completed", "failed", "cancelled", "unknown"):
                    name, args = "job_output", dict(job_id=self.server.job, max_bytes=4096)
                else:
                    time.sleep(.05)
                    name, args = "job_status", dict(job_id=self.server.job)
        message = dict(role="assistant", content="Checked")
        if name:
            fn = dict(name=name, arguments=json.dumps(args))
            message = dict(role="assistant", tool_calls=[dict(id=str(len(results)), type="function", function=fn)])
        body = wire(dict(choices=[dict(index=0, message=message, finish_reason="tool_calls" if name else "stop")]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run(label, program, argv, *, ordinary=False, mode="agent", denied=False, invalid_endpoint=False, expected=0):
    case = root / label
    work, state = case / "work", case / "state"
    work.mkdir(parents=True)
    state.mkdir(mode=0o700)
    (work / "test file").write_text("alpha")
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store and sdk.lib.dc_add_chat(store, b"owned", b"CLI", b"" if ordinary else os.fsencode(work))
    sdk.get(store, "permissions.set", chat="owned", mode=mode)
    sdk.lib.dc_close(store)
    if invalid_endpoint:
        (state / "settings.json").write_bytes(wire(dict(hostExecDockerHost="invalid")))
    if label == "audit-failure":
        with sqlite3.connect(str(root / "name/state/conversations.sqlite")) as source:
            schema = source.execute("SELECT sql FROM sqlite_master WHERE name='discovery_audit'").fetchone()[0]
        with sqlite3.connect(str(state / "conversations.sqlite")) as db:
            db.execute(schema)
            db.execute("CREATE TRIGGER reject_discovery BEFORE INSERT ON discovery_audit BEGIN SELECT RAISE(ABORT,'fixture'); END")
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture", protocol="chat",
                  stream=False, desktop_auth="none", desktop_tools="ask", max_rounds=64, max_calls=64,
                  max_output_bytes=524288, tool_timeout_ms=10000)
    (case / "config").write_bytes(wire(config))
    (case / "input").write_text("Run only this predefined command and check the job.")
    server.action = dict(program=program, argv=argv)
    result = subprocess.run([host, state, case / "config", case / "input", "deny"],
                            capture_output=True, text=True, check=True, timeout=30)
    data = json.loads(result.stdout)
    results = [m["content"] for m in data["messages"] if m["role"] == "tool"]
    with sqlite3.connect(str(state / "conversations.sqlite")) as db:
        tables = {x[0] for x in db.execute("SELECT name FROM sqlite_master")}
        audit = db.execute("SELECT program,argv,via,state,exit_code FROM host_exec_audit").fetchall() if "host_exec_audit" in tables else []
        discovery = db.execute("SELECT query,probe_starts FROM discovery_audit").fetchall() if "discovery_audit" in tables else []
    row = dict(case=label, prompts=data["prompts"], audit=audit, discovery=discovery,
               first=results[0] if results else data["result"])
    row["last"] = results[-1] if results else None
    rows.append(row)
    report.write_text(json.dumps(rows, ensure_ascii=False, indent=2))
    assert data["prompts"] == (["host_exec"] if mode == "request" else []), row
    if denied:
        assert not audit and not (work / "refused").exists(), row
        return
    assert len(audit) == 1 and audit[0][2:] == ("host_policy", "returned", expected), row
    assert json.loads(audit[0][1]) == argv and audit[0][0].startswith("/"), row
    return work, json.loads(results[-1])["output"]


with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        work, output = run("name", "cksum", ["test file"])
        assert "test file" in output and ("program:cksum", 0) in rows[-1]["discovery"]
        work, output = run("absolute", "/usr/bin/printf", ["%s", "two words"], invalid_endpoint=True)
        assert output == "two words"
        work, output = run("write", "cp", ["test file", "result"])
        assert (work / "result").read_text() == "alpha"
        work, output = run("ordinary", "uname", ["-s"], ordinary=True)
        assert output.strip() == "Darwin"
        work, output = run("archive", "tar", ["cf", "out.tar", "test file"])
        with tarfile.open(work / "out.tar") as archive:
            assert archive.extractfile("test file").read() == b"alpha"
        run("nonzero", "false", [], expected=1)
        run("audit-failure", "touch", ["refused"], denied=True)
        assert "audit unavailable" in rows[-1]["first"]
        run("manual", "touch", ["refused"], mode="request", denied=True)
        for label, program in [("wrapper", "sh"), ("relative", "./cksum"), ("ssh", "ssh"),
                               ("unknown", "dunlin-missing-1219"), ("outside", "/tmp/cksum")]:
            run(label, program, [], denied=True)
    finally:
        server.shutdown()
print("PASS", len(rows), "host broker cases")
