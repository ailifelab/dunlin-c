"""通过真实签名宿主验证普通命令的发现、审批和执行。"""
import json
import os
import subprocess
import sys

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
        for entry in request["tools"]:
            fn = entry["function"]
            if fn["name"] in ("exec", "shell", "host_exec"):
                assert fn["parameters"]["properties"]["timeout_ms"]["maximum"] == 10000
        results = [m for m in request["messages"] if m["role"] == "tool"]
        name = None
        if not results:
            name, args = self.server.action
        else:
            try:
                last = json.loads(results[-1]["content"])
            except ValueError:
                last = {}
            prior = request["messages"][-2]["tool_calls"][0]["function"]["name"]
            if prior in ("host_exec", "ssh_exec") and last.get("state") == "submitted":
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


def run(label, action, expected, mode="agent", ordinary=False):
    case = root / label
    work, state = case / "work", case / "state"
    work.mkdir(parents=True)
    state.mkdir(mode=0o700)
    (work / "test file").write_text("alpha")
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store and sdk.lib.dc_add_chat(store, b"owned", b"CLI", b"" if ordinary else os.fsencode(work))
    sdk.get(store, "permissions.set", chat="owned", mode=mode)
    sdk.get(store, "remote_hosts.save", host=target, expectedRevision=0)
    sdk.lib.dc_close(store)
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture", protocol="chat",
                  stream=False, desktop_auth="none", desktop_tools="ask", max_rounds=64, max_calls=64,
                  max_output_bytes=524288, tool_timeout_ms=10000)
    (case / "config").write_bytes(wire(config))
    (case / "input").write_text("Run only this predefined command and check the job.")
    server.action = action
    result = subprocess.run([host, state, case / "config", case / "input", "deny"],
                            capture_output=True, text=True, check=True, timeout=30)
    data = json.loads(result.stdout)
    results = [m["content"] for m in data["messages"] if m["role"] == "tool"]
    with sqlite3.connect(str(state / "conversations.sqlite")) as db:
        tables = {x[0] for x in db.execute("SELECT name FROM sqlite_master")}
        audit = db.execute("SELECT program,argv,via,state,exit_code FROM host_exec_audit").fetchall() if "host_exec_audit" in tables else []

        remote = db.execute("SELECT target,state,ssh_spawned,exit_code FROM ssh_broker_audit").fetchall() if "ssh_broker_audit" in tables else []
    row = dict(case=label, prompts=data["prompts"], local=audit, remote=remote, results=results[:1]+results[-1:])
    rows.append(row)
    report.write_text(json.dumps(rows, ensure_ascii=False, indent=2))
    if report.stem == "before":
        return
    assert data["prompts"] == ([expected] if mode == "request" else []), row
    if mode == "request" or not expected:
        assert not remote and not audit, row
    elif expected == "host_exec":
        assert not remote and len(audit)==1 and audit[0][-2:]==("returned",0), row
        assert "test file" in json.loads(results[-1])["output"], row
    else:
        assert not audit and remote==[(target["name"],"returned",1,0)], row
        assert json.loads(results[-1])["output"].strip(), row


target = dict(name="fixture", host="127.0.0.1", port=2222, user="fixture",
              identity=str(root/"identity"), known_hosts=str(root/"known"))
if os.getenv("DUNLIN_ROUTE_TARGET"):
    target = json.loads(Path(os.environ["DUNLIN_ROUTE_TARGET"]).read_text())
else:
    for key in ("identity","known_hosts"):
        Path(target[key]).touch(mode=0o600)
alias = target["name"]
address = target["user"]+"@"+target["host"]
with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        run("shell", ("shell", dict(command="cksum 'test file'")), "host_exec")
        run("exec", ("exec", dict(executable="/usr/bin/cksum", argv=["test file"])), "host_exec")
        remote = ("shell", dict(command=f"ssh {alias} hostname"))
        run("timeout", ("exec", dict(executable="/usr/bin/ssh", argv=[alias,"uname","-s"], timeout_ms=5000)), "ssh_exec", "request")
        run("local-timeout", ("shell", dict(command="cksum 'test file'", timeout_ms=5000)), "host_exec")
        run("oversize", ("shell", dict(command="cksum 'test file'", timeout_ms=10001)), None)
        run("manual", remote, "ssh_exec", "request")
        run("ordinary-shell", remote, "ssh_exec", "request", ordinary=True)
        run("ordinary-exec", ("exec",dict(executable="/usr/bin/cksum",argv=["sample"])), "host_exec", "request", ordinary=True)
        run("port", ("shell", dict(command=f"ssh -p 1 {alias} hostname")), None)
        run("operator", ("shell", dict(command=f"ssh {alias} hostname && pwd")), None)
        run("user", ("shell", dict(command=f"ssh other@{alias} hostname")), None)
        run("explicit-key", ("shell", dict(command=f"ssh -i /tmp/mismatch {alias} hostname")), None)
        run("wrapped", ("exec", dict(executable="/bin/sh", argv=["-c",f"ssh {alias} hostname"])), "ssh_exec", "request")
        if not os.getenv("DUNLIN_ROUTE_TARGET"):
            run("scp", ("shell", dict(command="scp 'test file' fixture:/tmp/test-file")), "ssh_exec", "request")
        run("quoted", ("shell", dict(command=f"ssh {alias} 'hostname && uname -s'")), "ssh_exec", "request")
        run("probe", ("shell", dict(command="uname -s")), None)
        if os.getenv("DUNLIN_ROUTE_TARGET"):
            run("alias", remote, "ssh_exec")
            run("address", ("exec", dict(executable="/usr/bin/ssh", argv=["-p",str(target["port"]),address,"uname","-s"])), "ssh_exec")
            run("host", ("host_exec", dict(program="ssh", argv=[alias,"hostname"])), "ssh_exec", ordinary=True)
    finally:
        server.shutdown()
print("PASS", len(rows))
