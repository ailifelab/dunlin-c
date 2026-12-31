"""Actual headless Command owner with isolated storage, IPC and model effects."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import pty
import select
import socketserver
import subprocess
import sys
import tempfile
import threading
import time


cli, sdk = [str(Path(arg).resolve()) for arg in sys.argv[1:3]]
persistent_case = "--persistent-case" in sys.argv[3:]
ptc = tuple(str(Path(arg).resolve()) for arg in sys.argv[4:6]) if sys.argv[3:4] == ["--ptc"] else ()
lib = C.CDLL(sdk)
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
    ("dc_extensions_call", [P, S, P], P),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def decode(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


requests, errors = [], []
blocked = threading.Event()
release = threading.Event()
shell_id = None


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        global shell_id
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(body)
            messages = body["messages"]
            last = messages[-1]
            text = last.get("content")
            calls = []
            if last["role"] == "user" and text == "owned terminal file":
                assert "shell" in {tool["function"]["name"] for tool in body["tools"]}
                calls = [dict(type="function", id="file-write", function=dict(name="shell",
                    arguments=json.dumps(dict(command="printf 'File body' > owned.txt"))))]
            user = next(m["content"] for m in reversed(messages) if m["role"] == "user")
            if ptc and user in ("PTC write", "PTC deny"):
                offered = {tool["function"]["name"] for tool in body["tools"]}
                assert offered == {"run_code"}, offered
                if last["role"] == "user":
                    name = "ptc-approved.txt" if user == "PTC write" else "ptc-denied.txt"
                    args = json.dumps(dict(path=name, text="PTC file", expected_sha256="new"))
                    code = ("let outcome; try { await tools.write_file(" + args +
                            "); outcome = 'written' } catch(e) { outcome = e.status } return outcome")
                    calls = [dict(type="function", id="ptc-call", function=dict(name="run_code",
                        arguments=json.dumps(dict(description="Exact owned script", code=code))))]
                else:
                    result = json.loads(last["content"])
                    assert result["value"] == ("written" if user == "PTC write" else "denied"), result
            if persistent_case and user in ("start real shell", "reuse real shell"):
                if last["role"] == "user":
                    assert "shell_session_run" in {entry["function"]["name"] for entry in body["tools"]}
                    shell = (dict(command="export OWNED_VALUE=persisted; printf once >> shell.txt")
                             if user == "start real shell" else
                             dict(session_id=shell_id,command='printf "%s" "$OWNED_VALUE"'))
                    calls = [dict(type="function", id="shell-run", function=dict(
                        name="shell_session_run", arguments=json.dumps(shell)))]
                elif last["role"] == "tool":
                    observed = json.loads(last["content"])
                    if user == "start real shell":
                        shell_id = observed["session_id"]
                    else:
                        assert observed["session_id"] == shell_id and observed["output"] == "persisted", observed
            if last["role"] == "user" and text in ("wait for cancel", "wait for crash"):
                blocked.set()
                release.wait(15)
            message = dict(role="assistant", content=None if calls else "BACKGROUND_RESULT")
            if calls:
                message["tool_calls"] = calls
            raw = json.dumps(dict(choices=[dict(index=0, message=message,
                             finish_reason="tool_calls" if calls else "stop")])).encode()
            content_type = "application/json"
            if body.get("stream"):
                for index, call in enumerate(calls):
                    call["index"] = index
                packet = dict(choices=[dict(index=0, delta=message, finish_reason=None)])
                end = dict(choices=[dict(index=0, delta={}, finish_reason="tool_calls" if calls else "stop")])
                raw = ("data: " + json.dumps(packet) + "\n\ndata: " + json.dumps(end) + "\n\ndata: [DONE]\n\n").encode()
                content_type = "text/event-stream"
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as error:
            errors.append(repr(error))


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with tempfile.TemporaryDirectory(prefix="dunlin-cli-owner-") as temporary, Server(("127.0.0.1", 0), Model) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    folder = Path(temporary)
    root, workspace = folder / "data", folder / "workspace"
    root.mkdir(mode=0o700)
    workspace.mkdir(mode=0o700)
    env = dict(os.environ)
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS"):
        env.pop(key, None)
    model_settings = dict(endpoint="http://127.0.0.1:{}/v1".format(server.server_port),
                          protocolName="chat", authentication="none")
    identity = lib.dc_identity_open(os.fsencode(root))
    store = lib.dc_open(os.fsencode(root))
    assert identity and store

    def command(*args, **options):
        return subprocess.run([cli, "--desktop-data", str(root), *args], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10,
                              cwd=str(folder), **options)

    def call(*args, code=0):
        p = command(*args)
        assert p.returncode == code, (args, p.returncode, p.stdout, p.stderr)
        return json.loads(p.stdout)

    def request(op, **args):
        return decode(lib.dc_workspace_request(store, json.dumps(dict(op=op, **args)).encode()))

    def read(op, **args):
        return decode(lib.dc_read_view(os.fsencode(root), json.dumps(dict(op=op, **args)).encode()))

    try:
        provider = dict(model_settings, id="provider", routeID="native-route", name="Owned provider")
        profile = dict(model_settings, id="profile", providerID="provider", model="fixture",
                       name="Owned model", maxOutput=256, contextLimit=65536, contextBudget=8192)
        providers, profiles = [provider], [profile]
        review_profile = profile
        if sys.platform == "darwin":
            # macOS 的项目工具定义和保留输入已超过 4096 窗口（工具面收敛后最小窗口
            # 实测约 6755）。仅把预算拒绝场景的默认模型窗口降到 4096，不改变输出
            # 上限或工具策略；Linux 保留 8192 供终端审批场景继续成立。
            review_profile = dict(profile, id="review", name="Owned review", model="fixture-review",
                                  contextBudget=65536)
            profiles.append(review_profile)
            profile["contextBudget"] = 4096
        if sys.platform.startswith("linux"):
            providers.append(dict(provider, id="protected", routeID="protected-route", name="Protected fixture",
                                  authentication="bearer", credentialID="owned-missing-test-key", credentialRevision=1))
            profiles.append(dict(profile, id="protected-model", providerID="protected", authentication="bearer",
                                 credentialID="owned-missing-test-key", credentialRevision=1))
        assert request("config.save", revision=0, providers=providers, models=profiles)["ok"]
        assert request("projects.create", id="project", name="Owned project", path=str(workspace),
                       model="profile", policy="ask", instructions="", context=[])["ok"]
        if ptc:
            for body in (dict(op="extensions.assets",path=ptc[0]),dict(op="compat.enable",node=ptc[1])):
                reply = decode(lib.dc_extensions_call(store,json.dumps(body).encode(),None))
                assert reply["ok"],reply
        assert command("owner").returncode == 69
        assert not (root / "command-server.json").exists()
    finally:
        lib.dc_close(store)
        lib.dc_identity_close(identity)

    process = None
    descriptor = root / "command-server.json"
    owner_args = [cli, "--desktop-data", str(root), "owner"]

    def until(function):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            assert process.poll() is None, process.communicate()
            result = function()
            if result:
                return result
            time.sleep(.05)
        raise AssertionError("Timed out waiting for native owner")

    def start_owner():
        global process
        process = subprocess.Popen(owner_args, cwd=str(folder), env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        until(lambda: descriptor.is_file() and json.loads(descriptor.read_text())["pid"] == process.pid)
        def ready():
            result = command("catalog")
            return result.returncode == 0 and json.loads(result.stdout)["ok"]
        until(ready)
        assert not (root / "mcp-server.json").exists()

    def settled(task):
        record = call("status", task)["data"]
        return record if record["state"] in ("completed", "failed", "cancelled", "unknown", "interrupted") else None

    def launch(request_id, prompt, project=None, terminal=False, model="fixture"):
        args = ["--terminal-approval"] if terminal else []
        args.extend(("start", "native-route", model, request_id, prompt))
        if project:
            args.append(project)
        return call(*args)["data"]["id"]

    def task_diagnostics(task_id):
        # 审批进程只显示终态。分开核对任务、已保存回合、模型请求和工作区效果。
        task = call("status", task_id)["data"]
        summary = {key: task.get(key) for key in ("id", "state", "chat_id", "bound_model_id",
                   "bound_project_id", "cancel_requested", "native_recovery_required", "text")}
        chat = task.get("chat_id")
        if chat:
            progress = read("chat.progress", chat=chat)
            summary["runStatus"] = progress.get("data", {}).get("runStatus")
            for op in ("tools.list", "receipts.list"):
                page = read(op, chat=chat)
                summary[op] = len(page["data"]["items"]) if page["ok"] else page.get("error")
        summary["requests"] = [(body["model"], len(body["messages"]), len(body.get("tools", [])))
                               for body in requests]
        summary["fixture_errors"] = len(errors)
        summary["owned_file"] = (workspace / "owned.txt").exists()
        return summary

    def check_project_budget():
        before = len(requests)
        task_id = launch("terminal-budget-4096", "owned terminal file", "project", terminal=True)
        until(lambda: settled(task_id))
        record = task_diagnostics(task_id)
        assert record["state"] == "failed" and "budget" in record["text"], record
        assert record["bound_model_id"] == "profile" and record["bound_project_id"] == "project", record
        assert record["runStatus"] == "budget" and record["cancel_requested"] is False, record
        assert record["native_recovery_required"] is False and len(requests) == before and not errors, record
        assert record["tools.list"] == record["receipts.list"] == 0 and not record["owned_file"], record
        chat_id = record["chat_id"]
        segment, = read("trace.segments", chat=chat_id)["data"]["items"]

        def events(kind):
            page = read("trace.events", chat=chat_id, segment=segment["id"], kind=kind)
            assert page["ok"], page
            return page["data"]["items"]

        # 按实际输入估算和预留量判定。工具定义会演进，不把某次观测的工具数量写死。
        event, = events("context.budget_unsatisfiable")
        budget = event["body"]
        assert budget["error"] == "budget_unsatisfiable" and budget["measure"] == "heuristic-token-estimate", budget
        assert budget["scope"] == "unchanged-inner-request" and budget["inputLimit"] == 0, budget
        assert budget["selectedWindow"] == 4096 and budget["maximumWindow"] == 65536, budget
        assert budget["outputReserve"] == 256 and budget["protocolReserve"] == 512, budget
        assert budget["minimumWindow"] == budget["protectedInput"] + 256 + 512 + 1, budget
        assert 4096 < budget["minimumWindow"] <= 65536 and budget["canRaiseWithinLimits"] is True, budget
        assert not events("model.transport") and not events("approval.request"), record
        # 仅使用当前任务的公开诊断，不让终端依赖聊天中恰巧排在最前的轨迹。
        diagnosis = call("status", task_id)["data"].get("diagnostic")
        assert diagnosis == dict(status="budget", transportObserved=False, approvalObserved=False,
                                 context={k: budget[k] for k in ("measure", "selectedWindow", "minimumWindow",
                                                               "maximumWindow", "canRaiseWithinLimits")}), diagnosis
        message, = read("chat.messages", chat=chat_id)["data"]
        assert message["role"] == "user" and message["content"] == "owned terminal file"
        # 上下文不足不能当作轮数暂停来继续，原任务也不得重放。
        refused = call("continue", task_id, "budget-not-paused", code=1)
        assert refused["data"]["error"] == "native_review_required_or_not_budget_paused", refused
        assert call("status", task_id)["data"]["state"] == "failed", record
        assert len(requests) == before and not errors and not (workspace / "owned.txt").exists(), record
        print("PASS project context 4096 failed before model and approval, input retained, no continuation or writes",
              budget, flush=True)
        return task_id, diagnosis

    def approve_review(task_id,marker,forbidden_path=None,allow=True,cancel=False):
        master, slave = pty.openpty()
        reviewer = subprocess.Popen([cli, "--desktop-data", str(root), "review", task_id],
                                    cwd=str(folder), env=env, stdin=slave, stdout=slave, stderr=slave)
        os.close(slave)
        try:
            output = b""
            deadline = time.monotonic() + 6
            while b"Allow this exact call once?" not in output and time.monotonic() < deadline:
                if select.select([master], [], [], .2)[0]:
                    output += os.read(master, 4096)
            assert b"Allow this exact call once?" in output and marker in output, (output, task_diagnostics(task_id))
            assert not forbidden_path or not forbidden_path.exists()
            if marker == b"owned.txt":
                # 只接受本夹具的完整写文件提案，路径或内容不符时不能向终端发送肯定答复。
                tool, args = output.split(b"Allow this exact call once?", 1)[0].strip().splitlines()
                assert tool == b"Native tool shell"
                assert json.loads(args) == dict(command="printf 'File body' > owned.txt")
            if cancel:
                assert call("cancel", task_id)["ok"]
                cancelled = until(lambda: settled(task_id))
                assert cancelled["state"] == "cancelled", cancelled
                assert not forbidden_path or not forbidden_path.exists()
                try:
                    assert reviewer.wait(timeout=3) != 0
                except subprocess.TimeoutExpired as error:
                    raise AssertionError("Cancelled task still has an interactive reviewer waiting for input") from error
                return
            time.sleep(.35)
            assert reviewer.poll() is None
            os.write(master, b"yes\n" if allow else b"no\n")
            assert reviewer.wait(timeout=10) == 0
        finally:
            os.close(master)
            if reviewer.poll() is None:
                reviewer.terminate()
                reviewer.wait(timeout=5)

    try:
        start_owner()
        assert command("owner").returncode == 69
        assert not lib.dc_identity_open(os.fsencode(root))
        assert not lib.dc_open(os.fsencode(root))
        task = launch("headless-first", "First headless input")
        first = until(lambda: settled(task))
        assert first["state"] == "completed" and first["text"] == "BACKGROUND_RESULT", (first, requests, errors)
        chat = first["chat_id"]
        followup = call("followup", chat, "headless-next", "Second headless input")["data"]["id"]
        assert until(lambda: settled(followup))["state"] == "completed"
        assert [m["content"] for m in requests[-1]["messages"] if m["role"] == "user"] == [
            "First headless input", "Second headless input"
        ]
        before = len(requests)
        if sys.platform.startswith("linux"):
            protected = call("start", "protected-route", "fixture", "headless-no-vault", "Authenticated fixture")["data"]["id"]
            rejected = until(lambda: settled(protected))
            assert rejected["state"] == "failed" and "credential unavailable" in rejected["text"], rejected
            assert len(requests) == before
        denied = launch("gui-only", "owned terminal file", "project")
        assert until(lambda: settled(denied))["state"] == "failed" and len(requests) == before
        assert not (workspace / "owned.txt").exists()

        if sys.platform == "darwin":
            failed_budget, diagnosis = check_project_budget()
        cancelled_review = launch("terminal-cancelled", "owned terminal file", "project", terminal=True,
                                  model=review_profile["model"])
        approve_review(cancelled_review,b"owned.txt",workspace / "owned.txt",cancel=True)
        cancelled_record = task_diagnostics(cancelled_review)
        assert cancelled_record["bound_model_id"] == review_profile["id"], cancelled_record
        assert cancelled_record["cancel_requested"] is True and cancelled_record["runStatus"] == "cancelled", cancelled_record
        assert cancelled_record["receipts.list"] == 0 and len(requests) == before + 1, cancelled_record

        approved = launch("terminal-approved", "owned terminal file", "project", terminal=True,
                          model=review_profile["model"])
        until(lambda: call("status", approved)["data"]["state"] == "waiting_approval")
        approve_review(approved,b"owned.txt",workspace / "owned.txt")
        completed = until(lambda: settled(approved))
        assert completed["state"] == "completed" and (workspace / "owned.txt").read_text() == "File body"
        # shell 时代的写效果暂不产生逐文件回执（P0-0 待办：回执统一挂 shell 层）。
        # 效果用落盘内容与已提交的 shell 工具记录核对，文件历史回执允许为空。
        receipts = read("receipts.list", chat=completed["chat_id"])
        assert receipts["ok"], receipts
        records = read("tools.list", chat=completed["chat_id"])
        assert records["ok"] and [item["name"] for item in records["data"]["items"]] == ["shell"], records
        assert completed["bound_model_id"] == review_profile["id"]
        assert len(requests) == before + 3 and all(body["model"] == review_profile["model"] for body in requests[before:])
        assert requests[-1]["messages"][-1]["tool_call_id"] == "file-write"
        print("PASS terminal reviews: context", review_profile["contextBudget"], "tools", len(requests[before]["tools"]),
              "cancelled without receipt, approved once with one receipt and model followup", flush=True)

        if ptc:
            args = ("start","native-route","fixture","ptc-first","PTC write","project")
            flags = ("--terminal-approval","--ptc-only")
            assert command("--ptc-only",*args).returncode == 64
            before = len(requests)
            missing = call(*flags,*args[:3],"ptc-no-engine",*args[4:])["data"]["id"]
            assert until(lambda: settled(missing))["state"] == "failed"
            assert len(requests) == before and not (workspace / "ptc-approved.txt").exists()
            assert process.poll() is None
            process.terminate()
            assert process.wait(timeout=8) == 0 and not descriptor.exists()
            assert command("--compat-assets",str(folder / "bad-assets"),"owner").returncode == 69
            owner_args[3:3] = ["--compat-assets",ptc[0]]
            start_owner()
            no_project = call(*flags,"followup",chat,"ptc-no-project","PTC write","ask")["data"]["id"]
            assert until(lambda: settled(no_project))["state"] == "failed" and len(requests) == before
            task_id = call(*flags,*args)["data"]["id"]
            until(lambda: call("status",task_id)["data"]["state"] == "waiting_approval")
            approved_file = workspace / "ptc-approved.txt"
            approve_review(task_id,b"ptc-approved.txt",approved_file)
            done = until(lambda: settled(task_id))
            assert done["state"] == "completed" and approved_file.read_text() == "PTC file", (done,errors)
            assert call(*flags,*args)["data"]["id"] == task_id
            conflict = call("--terminal-approval",*args,code=1)
            assert conflict["data"]["error"] == "request_id_conflict", conflict
            target = done["chat_id"]
            refused = call(*flags,"followup",target,"ptc-followup","PTC deny","ask")["data"]["id"]
            until(lambda: call("status",refused)["data"]["state"] == "waiting_approval")
            denied_file = workspace / "ptc-denied.txt"
            approve_review(refused,b"ptc-denied.txt",denied_file,allow=False)
            assert until(lambda: settled(refused))["state"] == "completed" and not denied_file.exists()
            records = read("tools.list",chat=target,query="run_code")["data"]["items"]
            assert len(records) == 2, records
            subcalls = [read("tools.detail",chat=target,id=r["id"])["data"]["subcalls"] for r in records]
            assert {calls[0]["status"] for calls in subcalls if len(calls)==1} == {"completed","denied"},subcalls
            print("PASS Command PTC-only start and followup, exact terminal approval, durable nested receipts and fail-closed prerequisites")

        if persistent_case:
            start_args = ("start","native-route","fixture","shell-cli-start","start real shell","project")
            assert command("--persistent-shell",*start_args).returncode == 64
            launched = call("--persistent-shell","--terminal-approval",*start_args)["data"]["id"]
            until(lambda: call("status", launched)["data"]["state"] == "waiting_approval")
            approve_review(launched,b"shell.txt",workspace / "shell.txt")
            shell_job = until(lambda: settled(launched))
            assert shell_job["state"] == "completed" and shell_id and not errors, (shell_job,errors)
            assert (workspace / "shell.txt").read_text() == "once"
            assert call("--persistent-shell","--terminal-approval",*start_args)["data"]["id"] == launched
            assert not call("--terminal-approval",*start_args,code=1)["ok"]
            next_args = ("followup",shell_job["chat_id"],"shell-cli-next","reuse real shell","ask")
            same = call("--persistent-shell","--terminal-approval",*next_args)["data"]["id"]
            until(lambda: call("status", same)["data"]["state"] == "waiting_approval")
            approve_review(same,shell_id.encode())
            assert until(lambda: settled(same))["state"] == "completed" and not errors, errors
            print("PASS real headless Command persistent Bash, exact PTY approvals, cross-request state retention and idempotent submission")

        slow = launch("headless-cancel", "wait for cancel")
        assert blocked.wait(5)
        assert call("cancel", slow)["ok"]
        assert until(lambda: settled(slow))["state"] == "cancelled"
        release.set()
        process.terminate()
        assert process.wait(timeout=8) == 0 and not descriptor.exists()
        before = len(requests)
        start_owner()
        assert call("status", task)["data"]["state"] == "completed"
        assert "diagnostic" not in call("status", task)["data"]
        if sys.platform == "darwin":
            assert call("status", failed_budget)["data"]["diagnostic"] == diagnosis
            print("PASS task-specific context diagnosis retained after later tasks and restart without replay")
        assert launch("headless-first", "First headless input") == task
        assert len(requests) == before
        blocked.clear();release.clear()
        interrupted = launch("headless-crash", "wait for crash")
        assert blocked.wait(5)
        process.kill()
        process.wait(timeout=8)
        release.set()
        before = len(requests)
        start_owner()
        result = call("status", interrupted)["data"]
        assert result["state"] == "interrupted" and result["native_recovery_required"], result
        assert launch("headless-crash", "wait for crash") == interrupted and len(requests) == before
        assert not errors, errors
    finally:
        release.set()
        if process and process.poll() is None:
            process.terminate()
            process.wait(timeout=8)
        server.shutdown()
    assert not descriptor.exists()
    identity = lib.dc_identity_open(os.fsencode(root))
    store = lib.dc_open(os.fsencode(root))
    assert identity and store
    lib.dc_close(store)
    lib.dc_identity_close(identity)
print("PASS headless Command owner leases, stored model, followup, real approved file receipt, cancellation, graceful handoff, crash restart and no replay")
