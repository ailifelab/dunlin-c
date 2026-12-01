"""Actual GTK owner, Command and MCP with an isolated HTTP model and files.

Run inside an owned X11/DBus session. Tool writes are denied through the real
native dialog. No user credentials, installed application or live account used.
"""
import ctypes as C
import http.server
import json
import os
import pty
import select
from pathlib import Path
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi


build = Path(sys.argv[1]).resolve()
sdk = C.CDLL(str(build / "lib/libdunlin-desktop.so.1"))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P),
    ("dc_workspace_request", [P, S], P), ("dc_close", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_agent_execute", [P, S, S, S, P], P),
    ("dc_attachment_stage", [P, S, S, S, S, C.c_int, P, C.c_size_t], P),
    ("dc_read_view", [S, S], P), ("dc_free", [P], None),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def take(raw):
    assert raw
    try:
        result = json.loads(C.string_at(raw))
        assert result["ok"], result
        return result.get("data")
    finally:
        sdk.dc_free(raw)


requests = []
model_errors = []
slow_started = threading.Event()
release_slow = threading.Event()
mail_started = threading.Event()
release_mail = threading.Event()
interrupt_started = threading.Event()
release_interrupt = threading.Event()
interrupt_replied = threading.Event()


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(body)
            messages = body["messages"]
            user = next(m["content"] for m in reversed(messages) if m["role"] == "user")
            tool = messages[-1]["role"] == "tool"
            if user == "native-live-mail" and not tool:
                mail_started.set()
                assert release_mail.wait(35), "mail was not enqueued during the held request"
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="native-live-read", type="function", function=dict(
                        name="read_file", arguments=json.dumps(dict(path="source.txt"))))])
            elif "ACTIVE_GTK_MAIL" in user:
                assert any(m.get("tool_call_id")=="native-live-read" and "SOURCE_NATIVE_3741" in m["content"]
                           for m in messages)
                reply=dict(role="assistant",content="GTK_LIVE_MAIL_RECEIVED")
            elif user == "send direct native wake" and not tool:
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="gtk-send-wake", type="function", function=dict(name="send_child_message",
                        arguments=json.dumps(dict(agent_id="gtk-seed-child", id="gtk-wake",
                                                  message="GTK_COLD_WAKE"))))])
            elif user == "send direct native uplink" and not tool:
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="gtk-send-uplink", type="function", function=dict(name="send_parent_message",
                        arguments=json.dumps(dict(id="gtk-uplink", message="GTK_COLD_UPLINK"))))])
            elif "[子任务结算" in user:
                assert "GTK_AUTO_WAKE_DONE" in user and "agent-gtk-seed-child" in user
                assert any(m["role"] == "user" and m["content"] == "native parent history" for m in messages)
                reply = dict(role="assistant", content="GTK_PARENT_REPORT_DONE")
            elif "GTK_COLD_WAKE" in user:
                assert any(m["role"] == "user" and m["content"] == "native child history" for m in messages)
                reply = dict(role="assistant", content="GTK_AUTO_WAKE_DONE")
            elif "GTK_COLD_UPLINK" in user:
                assert any(m["role"] == "user" and m["content"] == "native parent history" for m in messages)
                reply = dict(role="assistant", content="GTK_AUTO_UPLINK_DONE")
            elif user == "native-directed-interrupt":
                interrupt_started.set()
                assert release_interrupt.wait(35)
                interrupt_replied.set()
                reply = dict(role="assistant", content="MODEL_REPLIED_TOO_LATE")
            elif user == "native-read" and not tool:
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="owned-read", type="function", function=dict(
                        name="read_file", arguments=json.dumps(dict(path="source.txt"))))])
            elif user == "native-deny" and not tool:
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="owned-denied-write", type="function", function=dict(
                        name="write_file", arguments=json.dumps(dict(path="forbidden.txt", text="DENIED", expected_sha256="new"))))])
            elif user == "terminal-write" and not tool:
                reply = dict(role="assistant", content=None, tool_calls=[dict(
                    id="owned-reviewed-write", type="function", function=dict(
                        name="write_file", arguments=json.dumps(dict(path="terminal.txt", text="OWNED_REVIEWED", expected_sha256="new"))))])
            elif user == "native-read":
                assert "SOURCE_NATIVE_3741" in messages[-1]["content"], messages[-1]
                reply = dict(role="assistant", content="READ_SOURCE_NATIVE_3741")
            else:
                if user == "native-slow":
                    slow_started.set()
                    release_slow.wait(20)
                reply = dict(role="assistant", content="NATIVE_MODEL_RESULT")
            data = json.dumps(dict(choices=[dict(index=0, message=reply,
                finish_reason="tool_calls" if reply.get("tool_calls") else "stop")])).encode()
            self.send_response(200)
            if body.get("stream"):
                for index, call in enumerate(reply.get("tool_calls", [])):
                    call["index"]=index
                packet = dict(choices=[dict(index=0, delta=reply, finish_reason=None)])
                end = dict(choices=[dict(index=0, delta={},
                    finish_reason="tool_calls" if reply.get("tool_calls") else "stop")])
                data = ("data: " + json.dumps(packet) + "\n\ndata: " + json.dumps(end)
                        + "\n\ndata: [DONE]\n\n").encode()
            self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass
        except BaseException as error:
            model_errors.append(repr(error))


class ModelServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def wait_for(function, process, label):
    end = time.monotonic() + 35
    while time.monotonic() < end:
        assert process.poll() is None, (label, process.returncode)
        result = function()
        if result:
            return result
        time.sleep(.1)
    raise AssertionError("Timed out waiting for " + label)


def walk(node):
    yield node
    for index in range(node.get_child_count()):
        child = node.get_child_at_index(index)
        if child:
            yield from walk(child)


with tempfile.TemporaryDirectory(prefix="dunlin-gtk-native-") as temporary, \
        ModelServer(("127.0.0.1", 0), Model) as model:
    folder = Path(temporary)
    root, workspace = folder / "state", folder / "project"
    root.mkdir(mode=0o700)
    workspace.mkdir()
    (workspace / "source.txt").write_text("SOURCE_NATIVE_3741")
    identities = sdk.dc_identity_open(os.fsencode(root))
    assert identities
    identity = Path(next(row["directory"] for row in take(
        sdk.dc_identity_request(identities, b'{"op":"list"}')) if row["selected"]))
    sdk.dc_identity_close(identities)
    store = sdk.dc_open(os.fsencode(identity))
    assert store
    provider = dict(id="fixture", routeID="owned", name="Fixture",
                    endpoint=f"http://127.0.0.1:{model.server_port}/v1",
                    protocolName="chat", authentication="none")
    profile = dict(provider, id="profile", providerID="fixture", model="fixture-model",
                   maxOutput=512, contextLimit=262144, contextBudget=32768)
    del profile["routeID"]
    for request in [dict(op="config.save", revision=0, providers=[provider], models=[profile]),
                    dict(op="projects.create", id="project", name="Owned project", path=str(workspace),
                         model="profile", policy="ask", instructions="", context=[])]:
        take(sdk.dc_workspace_request(store, json.dumps(request).encode()))
    assert sdk.dc_add_chat(store, b"followup-chat", b"Existing native chat", os.fsencode(workspace))
    for field, value in [("model", "profile"), ("draft", "preserve this native draft")]:
        take(sdk.dc_workspace_request(store, json.dumps(dict(op="chats.update", id="followup-chat",
                                                              field=field, value=value)).encode()))
    draft_attachment = b"UNSENT_NATIVE_ATTACHMENT"
    staged = take(sdk.dc_attachment_stage(store, b"followup-chat", None, b"local.txt", b"file",
                                           2, draft_attachment, len(draft_attachment)))
    for chat in (b"gtk-mail-sender", b"gtk-mail-receiver"):
        assert sdk.dc_add_chat(store, chat, chat, os.fsencode(workspace))
        take(sdk.dc_workspace_request(store,json.dumps(dict(
            op="chats.update",id=chat.decode(),field="model",value="profile")).encode()))
    mail = dict(op="agents.send", project="project", sender="gtk-mail-receiver", receiver="gtk-mail-sender",
                id="gtk-mail", text="Native pending revision", target="next-turn")
    mailed = take(sdk.dc_workspace_request(store, json.dumps(mail).encode()))["sequence"]
    sdk.dc_close(store)
    threading.Thread(target=model.serve_forever, daemon=True).start()
    env = dict(os.environ, GDK_BACKEND="x11", NO_AT_BRIDGE="0", GTK_MODULES="gail:atk-bridge",
               XDG_DATA_HOME=str(folder / "data"), XDG_CONFIG_HOME=str(folder / "config"),
               XDG_CACHE_HOME=str(folder / "cache"), LD_LIBRARY_PATH=str(build / "lib"))
    log = open(folder / "gtk.log", "wb")
    process = subprocess.Popen([str(build / "dunlin-copilot"), "--data-dir", str(root), "--mcp-server"],
                               env=env, stdout=log, stderr=log)
    try:
        descriptor = identity / "command-server.json"
        wait_for(descriptor.exists, process, "private owner descriptor")

        def cli(*arguments, code=0):
            result = subprocess.run([str(build / "command/dunlin"), "--desktop-data", str(root),
                                     *arguments], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert result.returncode in ((0, 1) if code is None else (code,)), (arguments, result.returncode, result.stdout, result.stderr)
            return json.loads(result.stdout)

        wait_for(lambda: cli("catalog", code=None)["ok"], process, "native public model catalog")
        first = cli("start", "owned", "fixture-model", "first", "native-text")["data"]["id"]

        def settled(task):
            row = cli("status", task)["data"]
            return row if row["state"] in ("completed", "failed", "unknown", "cancelled", "waiting_budget") else None

        result = wait_for(lambda: settled(first), process, "actual model result")
        assert result["state"] == "completed" and result["text"] == "NATIVE_MODEL_RESULT", (result, model_errors, requests)
        assert cli("start", "owned", "fixture-model", "first", "native-text")["data"]["id"] == first
        assert len(requests) == 1
        existing = cli("followup", "followup-chat", "existing-first", "native-text")["data"]["id"]
        result = wait_for(lambda: settled(existing), process, "existing chat input")
        assert result["state"] == "completed" and result["chat_id"] == "followup-chat", result
        followup = cli("followup", "followup-chat", "existing-second", "native-more")["data"]["id"]
        assert cli("followup", "followup-chat", "existing-second", "native-more")["data"]["id"] == followup
        result = wait_for(lambda: settled(followup), process, "same-chat followup")
        assert result["state"] == "completed" and result["chat_id"] == "followup-chat", result
        assert [m["content"] for m in requests[-1]["messages"] if m["role"] == "user"] == ["native-text", "native-more"]
        metadata = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"chats.metadata","id":"followup-chat"}'))
        assert metadata["draft"] == "preserve this native draft"
        attachment = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"attachments.pending","chat":"followup-chat"}'))
        assert attachment["id"] == staged["id"]
        assert draft_attachment.decode() not in json.dumps(requests[-1])
        Atspi.init()
        def app_nodes():
            desktop = Atspi.get_desktop(0)
            app = next((desktop.get_child_at_index(i) for i in range(desktop.get_child_count())
                        if desktop.get_child_at_index(i).get_process_id() == process.pid), None)
            return walk(app) if app else ()

        def widget(label):
            return next((n for n in app_nodes() if n.get_name() == label and n.get_n_actions()), None)

        def named(label, role=None):
            return next((node for node in app_nodes()
                         if node.get_name()==label and (role is None or node.get_role()==role)),None)

        def shell_preference():
            return take(sdk.dc_read_view(os.fsencode(identity),
                                         b'{"op":"permissions.shell.get","chat":"followup-chat"}'))

        assert shell_preference() == dict(enabled=False,supported=True)
        assert wait_for(lambda: widget("添加附件与上下文"), process, "adding context menu").do_action(0)
        label = "为当前聊天启用持久 Bash"
        assert wait_for(lambda: widget(label), process, "persistent Bash checkbox").do_action(0)
        wait_for(lambda: shell_preference()["enabled"], process, "saved chat opt-in")
        prefs = cli("followup", "followup-chat", "persistent-opt-in", "native-shell-catalog", "ask")["data"]["id"]
        assert wait_for(lambda: settled(prefs), process, "opt-in tool catalogue")["state"] == "completed"
        assert "shell_session_run" in {entry["function"]["name"] for entry in requests[-1]["tools"]}
        assert wait_for(lambda: widget("添加附件与上下文"), process, "reopen context menu").do_action(0)
        assert wait_for(lambda: widget(label), process, "disable persistent Bash").do_action(0)
        wait_for(lambda: not shell_preference()["enabled"], process, "revoked chat opt-in")
        print("PASS native GTK checkbox persists scoped opt-in and revocation, and the opted-in model receives Bash tools", flush=True)
        assert wait_for(lambda: widget("Agent 协作"), process, "fork collaboration page").do_action(0)
        goal = wait_for(lambda: named("子任务目标"), process, "fork task goal")
        assert goal.get_editable_text_iface().set_text_contents("native-fork-task")
        assert wait_for(lambda: widget("从当前聊天分支"), process, "fork current chat").do_action(0)

        def forked_job():
            rows = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"agents.list","project":"project"}'))
            return next((row for row in rows if row.get("forkSource")), None)

        try:
            job = wait_for(forked_job, process, "persisted fork source")
        except AssertionError:
            print([node.get_name() for node in app_nodes() if node.get_name()], flush=True)
            raise
        assert job["forkSource"] == "followup-chat", job
        assert wait_for(lambda: widget("运行项目队列"), process, "run fork queue").do_action(0)
        wait_for(lambda: forked_job()["state"] == "succeeded", process, "fork completion")
        users = [m["content"] for m in requests[-1]["messages"] if m["role"] == "user"]
        assert users[:2] == ["native-text", "native-more"] and "native-fork-task" in users[-1], users
        assert draft_attachment.decode() not in json.dumps(requests[-1]) and not model_errors
        print("PASS actual GTK forks the current chat and runs the fresh child with inherited history", flush=True)
        count = len(requests)
        unavailable = cli("followup", "missing-chat", "rejected-target", "must not be sent")["data"]["id"]
        assert wait_for(lambda: settled(unavailable), process, "missing chat refusal")["state"] == "failed"
        assert len(requests) == count
        task = cli("start", "owned", "fixture-model", "read", "native-read", "project")["data"]["id"]
        result = wait_for(lambda: settled(task), process, "actual project read")
        assert result["state"] == "completed" and result["text"] == "READ_SOURCE_NATIVE_3741", result
        messages = take(sdk.dc_read_view(os.fsencode(identity), json.dumps(dict(op="chat.messages", chat=result["chat_id"])).encode()))
        assert "SOURCE_NATIVE_3741" in json.dumps(messages)
        assert (workspace / "source.txt").read_text() == "SOURCE_NATIVE_3741"
        denied = cli("start", "owned", "fixture-model", "deny", "native-deny", "project")["data"]["id"]
        wait_for(lambda: cli("status", denied)["data"]["state"] == "waiting_approval", process, "native approval")
        Atspi.init()

        def deny_button():
            desktop = Atspi.get_desktop(0)
            app = next((desktop.get_child_at_index(i) for i in range(desktop.get_child_count())
                        if desktop.get_child_at_index(i).get_process_id() == process.pid), None)
            if app:
                return next((n for n in walk(app) if n.get_name() == "拒绝" and n.get_n_actions()), None)

        assert wait_for(deny_button, process, "real reject button").do_action(0)
        result = wait_for(lambda: settled(denied), process, "denied tool result")
        assert result["state"] == "failed", result
        assert not (workspace / "forbidden.txt").exists()
        terminal = cli("--terminal-approval", "start", "owned", "fixture-model",
                       "terminal-write", "terminal-write", "project")["data"]["id"]
        wait_for(lambda: cli("status", terminal)["data"]["state"] == "waiting_approval", process, "terminal approval")
        assert not (workspace / "terminal.txt").exists()
        noninteractive = subprocess.run([str(build / "command/dunlin"), "--desktop-data", str(root), "review", terminal],
                                        env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5)
        assert noninteractive.returncode == 64 and not (workspace / "terminal.txt").exists()
        master, tty = pty.openpty()
        reviewer = subprocess.Popen([str(build / "command/dunlin"), "--desktop-data", str(root), "review", terminal],
                                    stdin=tty, stdout=tty, stderr=tty, env=env, close_fds=True)
        os.close(tty)
        try:
            output = b""
            end = time.monotonic() + 8
            while b"Allow this exact call once?" not in output and time.monotonic() < end:
                if select.select([master], [], [], .2)[0]:
                    output += os.read(master, 4096)
            assert b"Allow this exact call once?" in output and b"OWNED_REVIEWED" in output, output
            assert not (workspace / "terminal.txt").exists()
            os.write(master, b"yes\n")
            assert reviewer.wait(timeout=10) == 0
        finally:
            os.close(master)
            if reviewer.poll() is None:
                reviewer.terminate()
                reviewer.wait(timeout=5)
        result = wait_for(lambda: settled(terminal), process, "terminal-approved tool result")
        assert result["state"] == "completed" and (workspace / "terminal.txt").read_text() == "OWNED_REVIEWED", result
        slow = cli("start", "owned", "fixture-model", "slow", "native-slow")["data"]["id"]
        assert slow_started.wait(10)
        assert cli("cancel", slow)["ok"]
        result = wait_for(lambda: settled(slow), process, "cancelled native model")
        assert result["state"] == "cancelled", result
        release_slow.set()
        peer = socket.socket(socket.AF_UNIX)
        peer.settimeout(5)
        peer.connect(json.loads((identity / "mcp-server.json").read_text())["socket"])
        with peer.makefile("rwb") as stream:
            for index, (method, params) in enumerate([
                ("initialize", dict(protocolVersion="2025-11-25", capabilities={}, clientInfo=dict(name="fixture", version="1"))),
                ("tools/list", {}),
            ]):
                stream.write(json.dumps(dict(jsonrpc="2.0", id=index + 1, method=method, params=params)).encode() + b"\n")
                stream.flush()
                reply = json.loads(stream.readline())
                assert "result" in reply, reply
                if method == "initialize":
                    stream.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
                    stream.flush()
                else:
                    assert len(reply["result"]["tools"]) == 6
            stream.write(json.dumps(dict(jsonrpc="2.0", id=3, method="tools/call", params=dict(
                name="dunlin_start_task", arguments=dict(request_id="mcp-default", prompt="native-text")))).encode()+b"\n")
            stream.flush()
            reply=json.loads(stream.readline())
            envelope=reply["result"]
            assert not envelope.get("isError"), envelope
            mcp_task=json.loads(envelope["content"][0]["text"])["id"]
            result=wait_for(lambda:settled(mcp_task),process,"MCP default-model task")
            assert result["state"]=="completed" and result["text"]=="NATIVE_MODEL_RESULT",result
        peer.close()
        handshake = [dict(jsonrpc="2.0", id=1, method="initialize", params=dict(
            protocolVersion="2025-11-25", capabilities={}, clientInfo=dict(name="bridge", version="1"))),
            dict(jsonrpc="2.0", method="notifications/initialized"),
            dict(jsonrpc="2.0", id=2, method="tools/list", params={})]
        wire = "".join(json.dumps(message) + "\n" for message in handshake).encode()
        bridge = subprocess.run([str(build / "dunlin-mcp"), "--descriptor",
                                 str(identity / "mcp-server.json")], input=wire,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, timeout=10)
        assert bridge.returncode == 0, bridge.stderr
        replies = [json.loads(line) for line in bridge.stdout.splitlines()]
        assert len(replies) == 2 and len(replies[1]["result"]["tools"]) == 6, replies
        before_restart = len(requests)
        process.terminate()
        process.wait(timeout=8)
        process = subprocess.Popen([str(build / "dunlin-copilot"), "--data-dir", str(root)],
                                   env=env, stdout=log, stderr=log)
        wait_for(lambda: descriptor.exists() and json.loads(descriptor.read_text())["pid"] == process.pid,
                 process, "reopened native owner")
        wait_for(lambda: cli("catalog", code=None)["ok"], process, "reopened model catalog")
        assert cli("status", first)["data"]["state"] == "completed"
        assert cli("start", "owned", "fixture-model", "first", "native-text")["data"]["id"] == first
        assert cli("status", followup)["data"]["state"] == "completed"
        assert cli("followup", "followup-chat", "existing-second", "native-more")["data"]["id"] == followup
        assert len(requests) == before_restart
        # The new command-only owner rejects MCP even on its live socket.
        peer = socket.socket(socket.AF_UNIX)
        peer.settimeout(5)
        peer.connect(json.loads(descriptor.read_text())["socket"])
        with peer.makefile("rwb") as stream:
            stream.write(json.dumps(handshake[0]).encode() + b"\n")
            stream.flush()
            assert "error" in json.loads(stream.readline())
        peer.close()
        assert not model_errors, model_errors
        print("PASS actual GTK owner/Command model, existing-chat history and draft, same-ID no replay including cold restart, project receipt, GTK denial, interactive terminal approval, cancellation, MCP and stdio bridge", flush=True)
        live=cli("followup","gtk-mail-receiver","active-inbox-native","native-live-mail","ask")["data"]["id"]
        assert mail_started.wait(10), (cli("status",live),model_errors)
        during=len(requests)
        assert wait_for(lambda: widget("Agent 协作"), process, "collaboration page").do_action(0)
        wait_for(lambda: any(node.get_name()=="等待接收 · 下一回合" for node in app_nodes()),
                 process, "native next-turn label")
        assert wait_for(lambda: widget("编辑消息"), process, "pending message edit").do_action(0)

        def message_editor():
            for node in app_nodes():
                if node.get_name() == "协作消息正文":
                    return node.get_editable_text_iface()
            return None

        editor = wait_for(message_editor, process, "message editor")
        assert editor.set_text_contents("Native revised message")
        assert wait_for(lambda: widget("保存消息"), process, "save native message edit").do_action(0)

        def pending_mail():
            rows = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"agents.messages","project":"project"}'))
            return next(row for row in rows if row["id"] == mailed)

        wait_for(lambda: pending_mail()["text"]=="Native revised message", process, "durable native edit")
        assert wait_for(lambda: widget("取消投递"), process, "pending message cancellation").do_action(0)
        wait_for(lambda: pending_mail()["state"]=="discarded", process, "durable native cancel")
        assert pending_mail()["target"]=="next-turn"
        sender=wait_for(lambda: named("发送对话",Atspi.Role.COMBO_BOX),process,"mail sender selector")
        receiver=wait_for(lambda: named("接收对话",Atspi.Role.COMBO_BOX),process,"mail receiver selector")
        members=take(sdk.dc_read_view(os.fsencode(identity),b'{"op":"agents.members","project":"project"}'))
        member_ids=[member["id"] for member in members]
        assert sender.get_selection_iface().select_child(member_ids.index("gtk-mail-sender"))
        assert receiver.get_selection_iface().select_child(member_ids.index("gtk-mail-receiver"))
        compose=wait_for(lambda: named("协作消息"),process,"mail composer")
        assert compose.get_editable_text_iface().set_text_contents("ACTIVE_GTK_MAIL")
        assert wait_for(lambda: widget("发送协作消息"),process,"send during model request").do_action(0)
        def active_pending():
            rows=take(sdk.dc_read_view(os.fsencode(identity),b'{"op":"agents.messages","project":"project"}'))
            return next((row for row in rows if row["text"]=="ACTIVE_GTK_MAIL"),None)
        pending=wait_for(active_pending,process,"durable inbox during blocked model")
        assert pending["receiver"]=="gtk-mail-receiver" and pending["state"]=="pending"
        assert len(requests)==during and not release_mail.is_set()
        release_mail.set()
        result=wait_for(lambda: settled(live),process,"native inbox reaches next model step")
        assert result["state"]=="completed" and result["text"]=="GTK_LIVE_MAIL_RECEIVED", (result,model_errors)
        assert active_pending()["state"]=="consumed" and len(requests)==during+1
        print("PASS actual GTK edits, cancels and sends while a model is blocked; the paired next step consumes the message", flush=True)
        process.terminate()
        process.wait(timeout=8)
        store = sdk.dc_open(os.fsencode(identity))
        assert store

        def write(op, **fields):
            return take(sdk.dc_workspace_request(store, json.dumps(dict(op=op, **fields)).encode()))

        approve_type = C.CFUNCTYPE(C.c_int, P, S, S)

        @approve_type
        def approve_seed(_, tool, args):
            return int((tool, json.loads(args)["id"]) in (
                (b"send_child_message", "gtk-wake"), (b"send_parent_message", "gtk-uplink")))

        class Hooks(C.Structure):
            _fields_ = [("user", P), ("event", P), ("approve", approve_type), ("cancelled", P)]

        seed_hooks = Hooks(None, None, approve_seed, None)
        try:
            revision = write("config.list")["revision"]
            seed_config = dict(write("config.model", id="profile", revision=revision), stream=False, desktop_tools="ask")
            def seed(job_id, task, parent="", chat=""):
                write("agents.create", id=job_id, project="project", model="profile", revision=revision,
                      task=task, parent=parent, chat=chat)

            def run_seed(run_id):
                raw = sdk.dc_agent_execute(store, run_id.encode(), json.dumps(seed_config).encode(), b"", C.byref(seed_hooks))
                assert raw
                try:
                    result = json.loads(C.string_at(raw))
                finally:
                    sdk.dc_free(raw)
                assert result["status"] == "completed", result

            for parent_id, child_id, sender_id, sender_task, sender_chat in (
                ("gtk-seed-ancestor", "gtk-seed-child", "gtk-seed-sender", "send direct native wake", "agent-gtk-seed-ancestor"),
                ("gtk-return-parent", "gtk-return-child", "gtk-return-sender", "send direct native uplink", "agent-gtk-return-child"),
            ):
                seed(parent_id, "native parent history")
                seed(child_id, "native child history", parent=parent_id)
                run_seed(parent_id)
                run_seed(child_id)
                seed(sender_id, sender_task, chat=sender_chat)
                run_seed(sender_id)
            write("agents.create", id="gtk-manual-untouched", project="project", model="profile",
                  revision=revision, task="manual work must stay queued")
            seed("gtk-interrupt-parent", "interrupt fixture parent")
            seed("gtk-interrupt-child", "native-directed-interrupt", parent="gtk-interrupt-parent")
            seed("gtk-interrupt-grand", "interrupt fixture grandchild", parent="gtk-interrupt-child")
            run_seed("gtk-interrupt-parent")
            pending_wakes = write("agents.nativePending")
            assert {row["chat"] for row in pending_wakes} == {"agent-gtk-seed-child", "agent-gtk-return-parent"}
        finally:
            sdk.dc_close(store)
        before = len(requests)
        process = subprocess.Popen([str(build / "dunlin-copilot"), "--data-dir", str(root)],
                                   env=env, stdout=log, stderr=log)

        def wake_jobs():
            rows = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"agents.list","project":"project"}'))
            return {job["id"]: job["state"] for job in rows}

        def continuations_finished():
            states = wake_jobs()
            return all(states.get(row["id"]) == "succeeded" for row in pending_wakes)

        wait_for(continuations_finished, process, "automatic native family continuations")
        def returned_report():
            rows=take(sdk.dc_read_view(os.fsencode(identity),b'{"op":"agents.messages","project":"project"}'))
            return next((row for row in rows if row["receiver"]=="agent-gtk-seed-ancestor"
                         and row["state"]=="consumed" and "[子任务结算" in row["text"]), None)
        report=wait_for(returned_report,process,"automatic settlement delivery")
        wait_for(lambda: wake_jobs().get("mail-wake-"+str(report["id"]))=="succeeded",
                 process,"parent settlement model")
        assert wake_jobs()["gtk-manual-untouched"] == "queued"
        assert len(requests) == before + 3
        for marker in ("GTK_COLD_WAKE", "GTK_COLD_UPLINK"):
            assert sum(marker in row["messages"][-1]["content"] for row in requests[before:]) == 1
        print("PASS GTK cold owner automatically continues approved family mail and leaves the manual queue alone", flush=True)
        print("PASS GTK delivers one automatic settlement to the original parent", flush=True)
        assert wait_for(lambda: widget("Agent 协作"), process, "directed interruption collaboration page").do_action(0)

        def target_button(label):
            return next((button for button in app_nodes() if button.get_name() == label and button.get_n_actions()
                         and any(node.get_name() == "native-directed-interrupt"
                                 for node in walk(button.get_parent()))), None)

        assert wait_for(lambda: target_button("运行"), process, "selected child run action").do_action(0)
        assert interrupt_started.wait(10)
        assert wait_for(lambda: target_button("中断此轮"), process, "selected child interrupt action").do_action(0)
        wait_for(lambda: wake_jobs().get("gtk-interrupt-child") == "cancelled", process, "child interrupt settlement")
        assert not interrupt_replied.is_set() and wake_jobs()["gtk-interrupt-grand"] == "queued"
        assert wake_jobs()["gtk-interrupt-parent"] == "succeeded"
        release_interrupt.set()
        print("PASS GTK click interrupts only the selected child before the model replies", flush=True)
    finally:
        release_slow.set()
        release_mail.set()
        release_interrupt.set()
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        log.close()
        print((folder / "gtk.log").read_text(errors="replace")[-2500:], flush=True)
        model.shutdown()
