"""Transfer a native desktop chat to the Command owner and back with isolated data."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import pty
import select
import shutil
import socketserver
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time


mac = sys.argv[1] == "--mac"
if mac:
    library, cli, gui = (Path(arg).resolve() for arg in sys.argv[2:5])
    round_budget = sys.argv[5:] == ["round-budget"]
else:
    build = Path(sys.argv[1]).resolve()
    library, cli, gui = build/"lib/libdunlin-desktop.so.1", build/"command/dunlin", build/"dunlin-copilot"
    round_budget = sys.argv[2:] == ["round-budget"]
ptc = tuple(Path(arg).resolve() for arg in sys.argv[3:]) if not mac and sys.argv[2:3] == ["ptc"] else ()
sdk = C.CDLL(str(library))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_open", [S], P), ("dc_close", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_free", [P], None),
    ("dc_extensions_call", [P, S, P], P), ("dc_read_view", [S, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result


requests = []


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(body)
        message = dict(role="assistant", content="HANDOFF_REPLY_" + str(len(requests)))
        finish = "stop"
        if round_budget:
            history = body["messages"]
            user = [item["content"] for item in history if item["role"] == "user"][-1]
            if user == "terminal-limit":
                finish = "length"
            else:
                start = max(i for i, item in enumerate(history) if item["role"] == "user")
                receipts = [item for item in history[start:] if item["role"] == "tool"]
                for item in receipts:
                    assert "HANDOFF_READ_ONLY_SOURCE" in item["content"], item
                if len(receipts) < 16:
                    finish = "tool_calls"
                    message = dict(role="assistant", content=None, tool_calls=[dict(
                        index=0, type="function", id=f"{user}-read-{len(receipts)}", function=dict(
                            name="read_file", arguments=json.dumps(dict(path="source.txt"))))])
                else:
                    message["content"] = "AFTER_ROUND_BUDGET"
        if ptc:
            offered = {tool["function"]["name"] for tool in body["tools"]}
            assert offered == {"run_code"}, offered
            history = body["messages"]
            user = [item["content"] for item in history if item["role"] == "user"][-1]
            previous = int(user.split("-")[1])
            if history[-1]["role"] == "user":
                args = json.dumps(dict(path=f"ptc-{previous}.txt",text=f"effect {previous}",expected_sha256="new"))
                code = ("try { await tools.write_file(" + args +
                        "); return 'written' } catch(e) { return e.status }")
                finish = "tool_calls"
                message = dict(role="assistant",content=None,tool_calls=[dict(
                    index=0,type="function",id=f"ptc-nested-{previous}",function=dict(
                        name="run_code",arguments=json.dumps(dict(description="Owned fixture write",code=code))))])
            else:
                assert history[-1]["role"] == "tool" and json.loads(history[-1]["content"])["value"] == (
                    "denied" if previous == 1 else "written"),history[-1]
                message["content"] = f"PTC_HANDOFF_REPLY_{previous}"
        if body.get("stream"):
            chunks = [
                dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
                dict(choices=[dict(index=0, delta={}, finish_reason=finish)]),
            ]
            data = ("".join("data: " + json.dumps(chunk) + "\n\n" for chunk in chunks)
                    + "data: [DONE]\n\n").encode()
            content_type = "text/event-stream"
        else:
            data = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason=finish)])).encode()
            content_type = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class ModelServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with tempfile.TemporaryDirectory(prefix="dunlin-native-handoff-") as directory, \
        ModelServer(("127.0.0.1", 0), Model) as server:
    folder = Path(directory)
    root = folder / "state"
    root.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(os.fsencode(root))
    assert catalog
    sdk.dc_identity_close(catalog)
    store = sdk.dc_open(os.fsencode(root))
    assert store
    try:
        endpoint = f"http://127.0.0.1:{server.server_port}/v1"
        provider = dict(id="provider", routeID="same-route", name="Handoff provider",
                        endpoint=endpoint, protocolName="chat", authentication="none")
        profile = dict(id="profile", providerID="provider", name="Handoff model",
                       endpoint=endpoint, protocolName="chat", authentication="none",
                       model="same-model", maxOutput=256, contextLimit=65536, contextBudget=8192)
        setup = [dict(op="config.save", revision=0, providers=[provider], models=[profile])]
        if round_budget or ptc:
            workspace = folder / "workspace"
            workspace.mkdir()
            (workspace / "source.txt").write_text("HANDOFF_READ_ONLY_SOURCE")
            setup.append(dict(op="projects.create", id="project", name="Budget fixture",
                              path=str(workspace), model="profile", policy="ask", instructions="", context=[]))
        for setup_request in setup:
            raw = sdk.dc_workspace_request(store, json.dumps(setup_request).encode())
            assert raw
            try:
                result = json.loads(C.string_at(raw))
                assert result["ok"], result
            finally:
                sdk.dc_free(raw)
    finally:
        sdk.dc_close(store)

    threading.Thread(target=server.serve_forever, daemon=True).start()
    env = dict(os.environ, HOME=str(folder),
               XDG_CONFIG_HOME=str(folder / "config"), XDG_DATA_HOME=str(folder / "data"),
               XDG_CACHE_HOME=str(folder / "cache"))
    if not mac:
        env.update(GDK_BACKEND="x11", LD_LIBRARY_PATH=str(build/"lib"))
    command = [str(cli), "--desktop-data", str(root)]
    desktop = [str(gui), "--data-dir", str(root)]

    def invoke(*args):
        return subprocess.run(command + list(args), env=env, cwd=directory,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)

    def call(*args):
        reply = invoke(*args)
        assert reply.returncode == 0, (args, reply.returncode, reply.stdout, reply.stderr)
        document = json.loads(reply.stdout)
        assert document["ok"], document
        return document["data"]

    def wait(process, probe):
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            assert process.poll() is None, process.returncode
            result = probe()
            if result:
                return result
            time.sleep(.05)
        raise AssertionError("Timed out waiting for owner task")

    def done(task):
        result = call("status", task)
        assert result["state"] not in ("failed", "unknown", "cancelled", "interrupted"), result
        return result if result["state"] == "completed" else None

    def settled(task):
        result = call("status", task)
        return result if result["state"] in ("completed", "failed", "waiting_budget", "unknown", "cancelled") else None

    def take(raw):
        assert raw
        try:
            return json.loads(C.string_at(raw))
        finally:
            sdk.dc_free(raw)

    def configure_engine():
        if len(ptc) == 3:
            compatibility = root / "Compatibility"
            compatibility.mkdir(mode=0o700,exist_ok=True)
            cache = compatibility / "dsh"
            cache.mkdir(mode=0o700,exist_ok=True)
            archive = cache / ptc[2].name
            shutil.copyfile(str(ptc[2]),str(archive))
            archive.chmod(0o600)
        connection = sdk.dc_open(os.fsencode(root))
        assert connection
        try:
            for operation in (dict(op="extensions.assets",path=str(ptc[0])),
                              dict(op="compat.enable",node=str(ptc[1]))):
                result = take(sdk.dc_extensions_call(connection,json.dumps(operation).encode(),None))
                assert result["ok"],result
        finally:
            sdk.dc_close(connection)

    def engine_ready():
        try:
            with sqlite3.connect(f"file:{root/'conversations.sqlite'}?mode=ro",uri=True) as db:
                return db.execute("SELECT state FROM compatibility_environment").fetchone() == ("ready",)
        except sqlite3.OperationalError:
            return False

    def review(task, path, allow):
        master, slave = pty.openpty()
        reviewer = subprocess.Popen(command + ["review",task],env=env,cwd=directory,
                                    stdin=slave,stdout=slave,stderr=slave)
        os.close(slave)
        try:
            terminal = b""
            deadline = time.monotonic() + 6
            while b"Allow this exact call once?" not in terminal and time.monotonic() < deadline:
                if select.select([master],[],[],.2)[0]:
                    terminal += os.read(master,4096)
            assert b"Native tool write_file" in terminal and path.name.encode() in terminal,terminal
            assert b"Allow this exact call once?" in terminal and not path.exists(),terminal
            os.write(master,b"yes\n" if allow else b"no\n")
            assert reviewer.wait(timeout=12) == 0
        finally:
            os.close(master)
            if reviewer.poll() is None:
                reviewer.terminate()
                reviewer.wait(timeout=5)

    def stop(process):
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

    with (folder / "owner.log").open("w+b") as log:
        headless = command + (["--compat-assets",str(ptc[0])] if ptc else []) + ["owner"]
        flags = ("--terminal-approval","--ptc-only")
        if ptc:
            without_engine = subprocess.Popen(desktop,env=env,cwd=directory,stdout=log,stderr=log)
            try:
                wait(without_engine,lambda: invoke("catalog").returncode == 0)
                for project in ("missing","project"):
                    task = call(*flags,"start","same-route","same-model",f"no-engine-{project}","ptc-0",project)["id"]
                    rejected = wait(without_engine,lambda: settled(task))
                    assert rejected["state"] == "failed" and not requests,rejected
            finally:
                stop(without_engine)
            configure_engine()
        chat = None
        tasks = []
        paused = None
        for index, argv in enumerate((desktop, headless, desktop)):
            process = subprocess.Popen(argv, env=env, cwd=directory, stdout=log, stderr=log)
            try:
                wait(process, lambda: invoke("catalog").returncode == 0)
                assert not sdk.dc_identity_open(os.fsencode(root))
                assert not sdk.dc_open(os.fsencode(root))
                assert invoke("owner").returncode == 69
                before = len(requests)
                if ptc:
                    wait(process,engine_ready)
                    args = (("start","same-route","same-model","ptc-start","ptc-0","project") if index == 0 else
                            ("followup",chat,f"ptc-next-{index}",f"ptc-{index}","ask"))
                    task = call(*flags,*args)["id"]
                    wait(process,lambda: call("status",task)["state"] == "waiting_approval")
                    path = workspace / f"ptc-{index}.txt"
                    review(task,path,allow=index != 1)
                    result = wait(process,lambda: done(task))
                    assert result["text"] == f"PTC_HANDOFF_REPLY_{index}",result
                    assert (path.read_text() == f"effect {index}") if index != 1 else not path.exists()
                    chat = chat or result["chat_id"]
                    assert result["chat_id"] == chat and call(*flags,*args)["id"] == task
                    assert len(requests) == before + 2,len(requests)
                    continue
                if round_budget:
                    if paused:
                        assert call("status", paused["id"])["state"] == "waiting_budget"
                        args = ("continue", paused["id"], f"continue-{index}")
                        assert call(*args)["id"] == paused["id"]
                        result = wait(process, lambda: settled(paused["id"]))
                        assert result["state"] == "completed" and result["text"] == "AFTER_ROUND_BUDGET", result
                        assert result["chat_id"] == paused["chat_id"], result
                        assert call(*args)["id"] == paused["id"]
                        assert len(requests) == before + 1, len(requests)
                        paused = None
                    if index < 2:
                        args = ("--terminal-approval", "start", "same-route", "same-model",
                                f"budget-{index}", f"round-{index}", "project")
                        before = len(requests)
                        task = call(*args)["id"]
                        paused = wait(process, lambda: settled(task))
                        assert paused["state"] == "waiting_budget", paused
                        assert len(requests) == before + 16, len(requests)
                    else:
                        task = call("start", "same-route", "same-model",
                                    "terminal-budget", "terminal-limit")["id"]
                        terminal = wait(process, lambda: settled(task))
                        assert terminal["state"] == "failed", terminal
                    continue
                if not tasks:
                    args = ("start", "same-route", "same-model", "handoff-0", "input-0")
                else:
                    assert all(call("status", task)["state"] == "completed" for task in tasks)
                    args = ("followup", chat, f"handoff-{index}", f"input-{index}")
                assert len(requests) == before
                task = call(*args)["id"]
                result = wait(process, lambda: done(task))
                assert result["text"] == f"HANDOFF_REPLY_{index + 1}", result
                chat = result["chat_id"] if chat is None else chat
                assert chat and result["chat_id"] == chat, result
                assert call(*args)["id"] == task
                assert len(requests) == before + 1
                tasks.append(task)
            except Exception:
                log.seek(0)
                print(log.read().decode(errors="replace")[-3000:], file=sys.stderr)
                raise
            finally:
                stop(process)
    server.shutdown()
    if ptc:
        def read(op, **args):
            result = take(sdk.dc_read_view(os.fsencode(root),json.dumps(dict(op=op,**args)).encode()))
            assert result["ok"],result
            return result["data"]
        rows = read("tools.list",chat=chat,query="run_code")["items"]
        assert len(rows) == 3,rows
        receipts = [read("tools.detail",chat=chat,id=row["id"])["subcalls"] for row in rows]
        assert sorted(calls[0]["status"] for calls in receipts if len(calls) == 1) == [
            "completed","completed","denied"],receipts
        assert all("grantID" in calls[0] for calls in receipts),receipts
        print("PASS GTK to Command owner to GTK: PTC-only, exact PTY approvals, durable nested receipts and no replay")
        sys.exit(0)
    if round_budget:
        assert len(requests) == 35, len(requests)
        print("PASS both directions: bounded round pause, preserved read receipts, explicit continuation, no replay; output limit remains terminal")
        sys.exit(0)
    for index, request in enumerate(requests):
        assert request["model"] == "same-model" and request["max_tokens"] == 256, request
        dialog = [message["content"] for message in request["messages"] if message["role"] in ("user", "assistant")]
        expected = []
        for prior in range(index):
            expected.extend((f"input-{prior}", f"HANDOFF_REPLY_{prior + 1}"))
        expected.append(f"input-{index}")
        assert dialog == expected, dialog
    host = "macOS GUI" if mac else "GTK"
    print("PASS {} to headless to {}: same chat, exact model and history, single writer, no replay".format(host, host))
