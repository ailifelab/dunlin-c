#!/usr/bin/env python3
"""Run the native Swift host against an isolated C store and loopback provider."""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sdk = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P), ("dc_close", [P], None),
    ("dc_bind_identity", [P, S], C.c_int), ("dc_workspace_request", [P, S], P),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_free", [P], None),
    ("dc_agent_execute", [P, S, S, S, P], P),
    ("dc_knowledge_call", [P, S], P), ("dc_knowledge_vector_call", [P, S], P),
]:
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def reply(fn, store, **request):
    value = fn(store, json.dumps(request).encode())
    assert value
    try:
        result = json.loads(C.string_at(value))
    finally:
        sdk.dc_free(value)
    assert result["ok"], result
    return result.get("data")


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/v1/embeddings":
            self.server.embeddings.append((self.headers.get("Authorization"), request))
            body = json.dumps(dict(object="list", model=request["model"],
                data=[dict(object="embedding", index=0, embedding=[1, 0])])).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.server.observations.append(request)
        messages = request["messages"]
        last = messages[-1]["content"]
        first = last.partition("\n")[0] if isinstance(last,str) else last
        if first == "native-macos-live-mail":
            (self.server.root / "started").touch()
            deadline = time.monotonic() + 30
            while not (self.server.root / "release").exists():
                assert time.monotonic() < deadline
                time.sleep(.03)
            result = dict(role="assistant", content=None, tool_calls=[dict(
                id="macos-live-read", type="function", function=dict(
                    name="read_file", arguments='{"path":"source.txt"}'))])
        elif "MACOS_AUTO_TURN" in last:
            assert "MACOS_LATER_TURN" not in last
            assert any(m["role"] == "assistant" and m["content"] == "MACOS_LIVE_MAIL_RECEIVED"
                       for m in messages)
            result = dict(role="assistant", content="MACOS_AUTO_TURN_DONE")
        elif "MACOS_LATER_TURN" in last:
            assert "MACOS_AUTO_TURN" not in last
            assert any(m["role"] == "assistant" and m["content"] == "MACOS_AUTO_TURN_DONE"
                       for m in messages)
            result = dict(role="assistant", content="MACOS_LATER_TURN_DONE")
        elif first == "macos-project-continuation":
            assert any(m.get("content")=="child seed" for m in messages)
            result = dict(role="assistant", content="MACOS_PROJECT_CONTINUED")
        elif first == "native-directed-interrupt":
            (self.server.root / "interrupt-started").touch()
            deadline = time.monotonic() + 35
            while not (self.server.root / "interrupt-release").exists():
                assert time.monotonic() < deadline
                time.sleep(.03)
            (self.server.root / "interrupt-replied").touch()
            result = dict(role="assistant", content="MODEL_REPLIED_TOO_LATE")
        elif "[子任务结算" in last:
            assert "MACOS_CHILD_WOKE" in last and "agent-seed-child" in last
            assert any(m["role"] == "user" and m["content"] == "parent seed" for m in messages)
            result = dict(role="assistant", content="MACOS_PARENT_REPORT_DONE")
        elif "MACOS_COLD_WAKE" in last:
            assert any(m["role"] == "user" and m["content"] == "child seed" for m in messages)
            result = dict(role="assistant", content="MACOS_CHILD_WOKE")
        elif "MACOS_COLD_UPLINK" in last:
            assert any(m["role"] == "user" and m["content"] == "parent seed" for m in messages)
            result = dict(role="assistant", content="MACOS_PARENT_WOKE")
        elif last == "send native cold wake":
            result = dict(role="assistant", content=None, tool_calls=[dict(
                id="macos-wake-tool", type="function", function=dict(name="send_child_message",
                    arguments='{"agent_id":"seed-child","id":"native-wake","message":"MACOS_COLD_WAKE"}'))])
        elif last == "send native cold uplink":
            result = dict(role="assistant", content=None, tool_calls=[dict(
                id="macos-uplink-tool", type="function", function=dict(name="send_parent_message",
                    arguments='{"id":"native-uplink","message":"MACOS_COLD_UPLINK"}'))])
        elif last in ("parent seed", "child seed") or messages[-1].get("tool_call_id") in (
            "macos-wake-tool", "macos-uplink-tool"
        ):
            result = dict(role="assistant", content="safe seed")
        elif last == "native ordinary seed":
            result = dict(role="assistant", content="MACOS_ORDINARY_SEED")
        elif last == "native ordinary branch":
            assert not request.get("tools")
            assert [m["content"] for m in messages if m["role"]=="user"] == [
                "native ordinary seed", "native ordinary branch"]
            result = dict(role="assistant", content="MACOS_ORDINARY_BRANCH")
        else:
            assert "MACOS_MAIL_REVISED" in last and "MACOS_MAIL_ORIGINAL" not in last
            assert any(m.get("tool_call_id") == "macos-live-read" and
                       "SOURCE_MACOS_LIVE_MAIL" in m["content"] for m in messages)
            result = dict(role="assistant", content="MACOS_LIVE_MAIL_RECEIVED")
        finish = "tool_calls" if result.get("tool_calls") else "stop"
        if request.get("stream"):
            for index, call in enumerate(result.get("tool_calls", [])):
                call["index"] = index
            event = dict(choices=[dict(index=0, delta=result, finish_reason=finish)])
            body = ("data: " + json.dumps(event) + "\n\ndata: [DONE]\n\n").encode()
        else:
            body = json.dumps(dict(choices=[dict(index=0,message=result,finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            if first != "native-directed-interrupt":
                raise


with tempfile.TemporaryDirectory(dir=sys.argv[3], prefix="macos-mail-case-") as temporary, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
    server.root = Path(temporary)
    server.observations = []
    server.embeddings = []
    knowledge = os.environ.get("DUNLIN_TEST_INBOX_KNOWLEDGE") == "1"
    data = server.root / "data"
    data.mkdir(mode=0o700)
    project = server.root / "project"
    project.mkdir()
    (project / "source.txt").write_text("SOURCE_MACOS_LIVE_MAIL")
    registry = sdk.dc_identity_open(os.fsencode(data))
    identity = next(row["directory"] for row in reply(sdk.dc_identity_request,registry,op="list") if row["selected"])
    sdk.dc_identity_close(registry)
    store = sdk.dc_open(os.fsencode(identity))
    assert store and sdk.dc_bind_identity(store,b"local")
    config = dict(id="fixture",name="Fixture",endpoint=f"http://127.0.0.1:{server.server_port}/v1",
                  model="fixture-native",protocolName="chat",maxOutput=256,authentication="none")
    revision = reply(sdk.dc_workspace_request,store,op="config.save",revision=0,providers=[],models=[config])["revision"]
    reply(sdk.dc_workspace_request,store,op="projects.create",id="project",name="Project",
          path=str(project),model="fixture",policy="ask",instructions="",context=[])
    if knowledge:
        (Path(identity) / "settings.json").write_text(json.dumps(dict(profileID="fixture",theme="system",
            showReasoning=False,knowledge=dict(memory=False,rag=True))))
        reply(sdk.dc_knowledge_vector_call,store,op="local.configure",enabled=True,port=server.server_port,
              ipv6=False,wireModel="native-inbox-embedding",version="r1",dimensions=2,requiresBearer=False)
        reply(sdk.dc_knowledge_call,store,op="knowledge.add",id="native-inbox-source",scope="project",
              scopeID="project",name="Native inbox source",text="航灯照亮海港。")
        pending=reply(sdk.dc_knowledge_vector_call,store,op="next")
        reply(sdk.dc_knowledge_vector_call,store,op="commit",job=pending["job"],
              ticket=pending["ticket"],vector=[1,0])
    for name in (b"sender",b"recipient"):
        assert sdk.dc_add_chat(store,name,name,os.fsencode(project))
        reply(sdk.dc_workspace_request,store,op="chats.update",id=name.decode(),field="model",value="fixture")
    threading.Thread(target=server.serve_forever,daemon=True).start()
    edit_config = dict(reply(sdk.dc_workspace_request, store, op="config.model", id="fixture", revision=revision),
                       stream=False, desktop_tools="ask")
    approve_type = C.CFUNCTYPE(C.c_int, P, S, S)

    @approve_type
    def approve(_, name, args):
        return int((name, json.loads(args)["id"]) in (
            (b"send_child_message", "native-wake"), (b"send_parent_message", "native-uplink")))

    class Hooks(C.Structure):
        _fields_ = [("user", P), ("event", P), ("approve", approve_type), ("cancelled", P)]

    hooks = Hooks(None, None, approve, None)

    def create(job, task, parent="", chat=""):
        reply(sdk.dc_workspace_request, store, op="agents.create", id=job, task=task, parent=parent,
              chat=chat, project="project", model="fixture", revision=revision)

    def run(job):
        raw = sdk.dc_agent_execute(store, job.encode(), json.dumps(edit_config).encode(), b"", C.byref(hooks))
        assert raw
        try:
            result = json.loads(C.string_at(raw))
        finally:
            sdk.dc_free(raw)
        assert result["status"] == "completed", result

    try:
        try:
            create("seed-parent", "parent seed")
            create("seed-child", "child seed", parent="seed-parent")
            run("seed-parent")
            run("seed-child")
            create("seed-wake", "send native cold wake", chat="agent-seed-parent")
            run("seed-wake")
            create("return-parent", "parent seed")
            create("return-child", "child seed", parent="return-parent")
            run("return-parent")
            run("return-child")
            create("seed-uplink", "send native cold uplink", chat="agent-return-child")
            run("seed-uplink")
            create("native-manual", "manual work stays queued")
            create("native-interrupt-parent", "parent seed")
            create("native-interrupt-child", "native-directed-interrupt", parent="native-interrupt-parent")
            create("native-interrupt-grand", "untouched grandchild", parent="native-interrupt-child")
            run("native-interrupt-parent")
            wakes = reply(sdk.dc_workspace_request, store, op="agents.nativePending")
            assert {wake["chat"] for wake in wakes} == {"agent-seed-child", "agent-return-parent"}
        finally:
            sdk.dc_close(store)
        before = len(server.observations)
        original = hashlib.sha256(b"MACOS_MAIL_ORIGINAL").hexdigest()
        subprocess.run([sys.argv[2],temporary,original,*[wake["id"] for wake in wakes],
                        "--data-dir",str(data)],check=True,timeout=80)
        automatic = os.environ.get("DUNLIN_TEST_AUTO_INBOX") == "1"
        continuation = os.environ.get("DUNLIN_TEST_PROJECT_CONTINUATION") == "1"
        assert len(server.observations)==before+8+2*automatic+continuation
        assert sum(r["messages"][-1]["content"].split("\n", 1)[0]=="macos-project-continuation"
                   for r in server.observations[before:]) == continuation
        assert sum("MACOS_AUTO_TURN" in r["messages"][-1]["content"]
                   for r in server.observations[before:]) == automatic
        assert sum("MACOS_LATER_TURN" in r["messages"][-1]["content"]
                   for r in server.observations[before:]) == automatic
        assert json.loads((Path(identity) / "settings.json").read_text())["general"]["projectInboxAutoTurn"] == automatic
        store = sdk.dc_open(os.fsencode(identity))
        assert store
        try:
            rows = reply(sdk.dc_workspace_request, store, op="agents.messages", project="project")
            queued = {r["text"]:r["state"] for r in rows if r["receiver"] == "recipient"}
            assert queued["MACOS_AUTO_TURN"] == ("consumed" if automatic else "pending")
            if automatic:
                assert queued["MACOS_LATER_TURN"] == "consumed"
        finally:
            sdk.dc_close(store)
        for marker in ("MACOS_COLD_WAKE", "MACOS_COLD_UPLINK"):
            assert sum(marker in request["messages"][-1]["content"] for request in server.observations[before:]) == 1
        if knowledge:
            markers=["MACOS_COLD_WAKE","MACOS_COLD_UPLINK"] + (["MACOS_AUTO_TURN","MACOS_LATER_TURN"] if automatic else [])
            for marker in markers:
                assert server.embeddings.count((None,dict(model="native-inbox-embedding",input=marker,
                    encoding_format="float")))==1,server.embeddings
                references=[r["messages"][-1]["content"] for r in server.observations[before:]
                            if marker in r["messages"][-1]["content"]]
                assert len(references)==1 and "native-inbox-source:chunk:0" in references[0],references
            print("PASS macOS WorkspaceStore binds inbox inference to the exact directed and queued mail")
    finally:
        (server.root / "release").touch()
        (server.root / "interrupt-release").touch()
        server.shutdown()
