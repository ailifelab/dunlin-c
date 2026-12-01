"""Observe a human's one-time approval of an owned MCP resource read on macOS.

See reports/development-plan-20261121/macos-build95-native-mcp-20261128/README.md
for the cancellation baseline. This script has no approval client or UI driver.
"""
import argparse
from contextlib import closing
import http.server
import json
import os
from pathlib import Path
import plistlib
import re
import socket
import sqlite3
import stat
import subprocess
import sys
import threading
import time

from desktop_skill_draft_management import SDK

URI = "fixture://native/owned-document"
CALL = "owned-resource-read"
PROMPT = "Read the owned fixture document once and report its marker."
MARKER = "OWNED_MCP_RESOURCE_8D3D"
MODEL = "owned-native-model"
PROJECT = "owned-native-project"
REPLAY_ID = "owned-native-resource-once"


class Fixture:
    def __init__(self):
        self.lock = threading.Lock()
        self.read_receipt = None
        self.model_requests = 0
        self.resource_attempts = []
        self.errors = []
        self.delivered = False

    def handle(self, path, request):
        with self.lock:
            if path == "/mcp":
                response = self.mcp(request)
                if response is None:
                    return 202, "", b""
                envelope = dict(jsonrpc="2.0", id=request["id"], result=response)
                return 200, "application/json", json.dumps(envelope).encode()
            assert path == "/v1/chat/completions", path
            return self.model(request)

    def mcp(self, request):
        method = request["method"]
        if "id" not in request:
            assert method == "notifications/initialized", method
            return None
        if method == "initialize":
            return dict(protocolVersion="2025-11-25", capabilities={"resources": {}},
                        serverInfo={"name": "Owned resource fixture", "version": "1"})
        if method == "tools/list":
            return {"tools": []}
        self.resource_attempts.append((method, request.get("params")))
        assert self.read_receipt is not None and len(self.resource_attempts) == 1
        assert self.resource_attempts[0] == ("resources/read", {"uri": URI})
        receipt = self.read_receipt()
        assert (receipt["stage"], receipt["allowed"], receipt["grant_status"]) == (
            "running", 1, "issued_once"), receipt
        self.delivered = True
        return {"contents": [{"uri": URI, "mimeType": "text/plain", "text": MARKER}]}

    def model(self, request):
        self.model_requests += 1
        assert request["model"] == "fixture"
        messages = request["messages"]
        user = next(message for message in reversed(messages) if message["role"] == "user")
        assert user["content"] == PROMPT
        if self.model_requests == 1:
            names = [row["function"]["name"] for row in request["tools"]
                     if row["function"]["name"].startswith("mcp__resource_read_")]
            assert len(names) == 1, names
            call = dict(id=CALL, type="function",
                        function=dict(name=names[0], arguments=json.dumps({"uri": URI})))
            message, finish = dict(role="assistant", tool_calls=[call]), "tool_calls"
        else:
            assert self.model_requests == 2 and self.delivered
            outputs = [json.loads(row["content"]) for row in messages
                       if row["role"] == "tool" and row["tool_call_id"] == CALL]
            assert len(outputs) == 1 and outputs[0]["serverName"] == "owned"
            assert outputs[0]["contents"] == [{"uri": URI, "mimeType": "text/plain", "text": MARKER}]
            message, finish = dict(role="assistant", content=MARKER), "stop"
        if request.get("stream"):
            if "tool_calls" in message:
                message["tool_calls"][0]["index"] = 0
            frames = [dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
                      dict(choices=[dict(index=0, delta={}, finish_reason=finish)])]
            body = "".join("data: " + json.dumps(frame) + "\n\n" for frame in frames)
            return 200, "text/event-stream", (body + "data: [DONE]\n\n").encode()
        body = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        return 200, "application/json", body.encode()

    def observe_pending(self, read_receipt):
        with self.lock:
            assert not self.errors and not self.resource_attempts and self.model_requests == 1
            receipt = read_receipt()
            assert (receipt["stage"], receipt["allowed"], receipt["grant_status"]) == (
                "awaiting", 0, "awaiting"), receipt
            self.read_receipt = read_receipt
            return receipt

    def verify_completed(self):
        with self.lock:
            assert not self.errors, self.errors
            assert self.model_requests == 2
            assert self.resource_attempts == [("resources/read", {"uri": URI})]


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        fixture = self.server.fixture
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            code, mime, body = fixture.handle(self.path, request)
        except (AssertionError, KeyError, TypeError, ValueError, StopIteration, sqlite3.Error) as error:
            with fixture.lock:
                fixture.errors.append(f"{self.path}: {error!r}")
            self.send_error(400)
            return
        self.send_response(code)
        if mime:
            self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def seed(library, data, workspace, url):
    sdk = SDK(library)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        response = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert response["ok"]
        identity, = [Path(row["directory"]).resolve(strict=True) for row in response["data"]
                     if row["selected"]]
        assert identity == data or data in identity.parents
    finally:
        sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        model = dict(id=MODEL, name="Owned native fixture", endpoint=url + "/v1", model="fixture",
                     protocolName="chat", maxOutput=4096, authentication="none")
        sdk.get(store, "config.save", revision=0, models=[model], providers=[])
        sdk.get(store, "projects.create", id=PROJECT, name="Owned MCP resource approval",
                path=str(workspace), instructions="", model=MODEL, policy="ask", context=[])
        revision = sdk.get(store, "mcp.list")["revision"]
        server = dict(serverName="owned", transport="streamable-http", enabled=True,
                      url=url + "/mcp", toolCallTimeoutMs=10000)
        sdk.get(store, "mcp.save", revision=revision, servers=[server])
    finally:
        sdk.lib.dc_close(store)
    settings = identity / "settings.json"
    settings.write_text(json.dumps(dict(profileID=MODEL, defaultProfileID=MODEL, theme="system")))
    settings.chmod(0o600)
    return identity


class NativeMCP:
    def __init__(self, stream):
        self.stream = stream
        self.request_id = 0

    def send(self, method, params=None, notification=False):
        request = dict(jsonrpc="2.0", method=method)
        if not notification:
            self.request_id += 1
            request["id"] = self.request_id
        if params is not None:
            request["params"] = params
        self.stream.write(json.dumps(request).encode() + b"\n")
        self.stream.flush()
        if not notification:
            response = json.loads(self.stream.readline())
            assert response.get("id") == self.request_id and "result" in response, response
            return response["result"]

    def call(self, name, **arguments):
        assert name in {"dunlin_status", "dunlin_catalog", "dunlin_start_task", "dunlin_task_status"}
        result = self.send("tools/call", dict(name=name, arguments=arguments))
        assert not result.get("isError"), result
        return json.loads(result["content"][0]["text"])


def wait(predicate, label, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(0.1)
    raise AssertionError(label)


def record(identity, chat):
    database = (identity / "conversations.sqlite").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(database, uri=True)) as db:
        rows = db.execute(
            """SELECT t.name,t.arguments,t.stage,t.outcome,g.args,g.allowed,g.status
                 FROM tool_records t JOIN grant_records g ON t.grant_id=g.id AND t.chat=g.chat
                WHERE t.chat=? AND t.call_id=?""", (chat, CALL)).fetchall()
    row, = rows
    tool, args, stage, outcome, grant_args, allowed, grant_status = row
    assert tool.startswith("mcp__resource_read_"), row
    assert json.loads(args) == json.loads(grant_args) == {"uri": URI}, row
    return dict(tool=tool, stage=stage, outcome=outcome, allowed=allowed, grant_status=grant_status)


def exercise(client, identity, stage, fixture, timeout):
    client.send("initialize", dict(protocolVersion="2025-11-25", capabilities={},
                                    clientInfo=dict(name="owned-fixture", version="1")))
    client.send("notifications/initialized", notification=True)
    wait(lambda: client.call("dunlin_status")["native_owner_ready"], "native owner unavailable", 12)
    assert client.call("dunlin_catalog")["models"] == [dict(id=MODEL, name="Owned native fixture")]
    args = dict(request_id=REPLAY_ID, prompt=PROMPT, model_id=MODEL, project_id=PROJECT, tools="ask")
    task = client.call("dunlin_start_task", **args)["id"]
    states = []
    terminal = {"completed", "failed", "unknown", "interrupted", "cancelled"}

    def read_job(target):
        job = client.call("dunlin_task_status", task_id=task)
        state = job["state"]
        if not states or state != states[-1]:
            states.append(state)
        return job if state in target or state in terminal else None

    pending = wait(lambda: read_job({"waiting_approval"}), "resource was not proposed", 30)
    assert pending["state"] == "waiting_approval", pending
    receipt = fixture.observe_pending(lambda: record(identity, pending["chat_id"]))
    (stage / "awaiting.json").write_text(json.dumps(dict(job=pending, receipt=receipt), indent=2) + "\n")
    print(f"Review the owned MCP read for {URI}, then click the native 「仅允许这一次」 button once.",
          flush=True)
    job = wait(lambda: read_job(terminal), "manual approval did not complete", timeout)
    assert job["state"] == "completed" and job["text"] == MARKER, job
    assert job["chat_id"] == pending["chat_id"] and job["bound_model_id"] == MODEL, job
    receipt = record(identity, job["chat_id"])
    assert (receipt["stage"], receipt["outcome"], receipt["allowed"], receipt["grant_status"]) == (
        "committed", "completed", 1, "expired"), receipt
    fixture.verify_completed()
    assert client.call("dunlin_start_task", **args)["id"] == task
    time.sleep(0.4)
    fixture.verify_completed()
    assert record(identity, job["chat_id"]) == receipt
    return dict(job=job, states=states, receipt=receipt, resource_requests=fixture.resource_attempts,
                model_requests=fixture.model_requests, replay_id=REPLAY_ID)


def launch(executable, stage, identity, fixture, timeout):
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=str(stage / "home"),
               TMPDIR=str(stage / "tmp"), XDG_CONFIG_HOME=str(stage / "config"),
               XDG_CACHE_HOME=str(stage / "cache"), XDG_DATA_HOME=str(stage / "data-home"),
               NO_PROXY="127.0.0.1,localhost", no_proxy="127.0.0.1,localhost")
    command = [str(executable), "--data-dir", str(stage / "data"), "--mcp-server"]
    with (stage / "native-process.log").open("w") as log:
        process = subprocess.Popen(command, stdout=log, stderr=log, env=env)
        sock_path = None
        try:
            descriptor = identity / "mcp-server.json"

            def opened():
                assert process.poll() is None, "isolated app exited"
                return descriptor.is_file()

            wait(opened, "isolated app did not publish an MCP descriptor", 20)
            info = json.loads(descriptor.read_text())
            assert info["pid"] == process.pid and info["protocol"] == "dunlin.mcp.local.v1", info
            instance = info["instance"]
            assert re.fullmatch("[0-9a-f]{32}", instance), info
            expected = Path(f"/tmp/dunlin-mcp-{os.geteuid()}/session-{process.pid}-{instance}.sock")
            assert Path(info["socket"]) == expected, info
            stats = expected.lstat()
            assert stat.S_ISSOCK(stats.st_mode) and stats.st_uid == os.geteuid()
            sock_path = expected
            with socket.socket(socket.AF_UNIX) as peer:
                peer.settimeout(5)
                peer.connect(str(sock_path))
                with peer.makefile("rwb") as stream:
                    return exercise(NativeMCP(stream), identity, stage, fixture, timeout)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=3)
            if sock_path is not None:
                sock_path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("stage", "app", "sdk"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--build-number", type=int, required=True)
    parser.add_argument("--interactive", action="store_true")
    parser.add_argument("--approval-timeout", type=int, default=120)
    args = parser.parse_args()
    if (sys.platform != "darwin" or not args.interactive or not __debug__
            or not 1 <= args.approval_timeout <= 600):
        parser.error("requires macOS, --interactive, assertions, and a 1–600 second manual approval timeout")
    stage = args.stage.parent.resolve(strict=True) / args.stage.name
    if os.path.lexists(stage):
        parser.error("stage must be a new task-owned directory")
    app, sdk = (item.resolve(strict=True) for item in (args.app, args.sdk))
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    if (app.suffix != ".app" or info.get("CFBundleIdentifier") != "org.dunlin.desktop"
            or info.get("CFBundleExecutable") != "Dunlin Copilot"
            or str(info.get("CFBundleVersion")) != str(args.build_number)):
        parser.error("expected an extracted Dunlin Copilot bundle matching --build-number")
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", app], check=True)
    stage.mkdir(mode=0o700)
    (stage / "OWNER").write_text("macOS operator-assisted MCP resource validation\n")
    for name in ("data", "workspace", "home", "tmp"):
        (stage / name).mkdir(mode=0o700)
    workspace = stage / "workspace"
    workspace.chmod(0o500)
    fixture = Fixture()
    result = None
    try:
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            server.fixture = fixture
            identity = seed(sdk, stage / "data", workspace, f"http://127.0.0.1:{server.server_port}")
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                result = launch(app / "Contents/MacOS/Dunlin Copilot", stage, identity, fixture,
                                args.approval_timeout)
            finally:
                server.shutdown()
                thread.join()
        assert not list(workspace.iterdir())
        (stage / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        print("PASS native one-time approval, exactly one owned MCP resource read and no replay.")
    finally:
        workspace.chmod(0o700)
        observed = dict(model_requests=fixture.model_requests, resource_attempts=fixture.resource_attempts,
                        pending_observed=fixture.read_receipt is not None, errors=fixture.errors)
        (stage / "fixture-observations.json").write_text(json.dumps(observed, indent=2) + "\n")


if __name__ == "__main__":
    main()
