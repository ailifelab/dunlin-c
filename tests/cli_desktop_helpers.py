"""隔离身份、真实本机服务和回环模型。第三参数可指定单独重链的服务库。"""
from contextlib import ExitStack, closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import threading
import time

from cli_desktop_controls import cli, sdk, P, S, I, data, encode, invoke, take
from desktop_fixture_sqlite import connect

service = C.CDLL(sys.argv[3]) if len(sys.argv) > 3 else sdk
for lib, name, args, result in (
    (sdk, "dc_bind_identity", [P, S], I),
    (sdk, "dc_open_agent_worker", [P], P),
    (sdk, "dc_helper_execute", [P, S, C.c_longlong, S, P], P),
    (sdk, "dc_helper_cancel", [P, S, C.c_longlong], I),
    (service, "dc_native_service_open_modes", [S, I, I], P),
    (service, "dc_native_service_set_inbox", [P, P, P], I),
    (service, "dc_native_service_catalog", [P, S, I], I),
    (service, "dc_native_service_close", [P], None),
    (service, "dc_native_service_drain", [P], None),
    (service, "dc_owner_take_helper", [P], P),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


class Fixture(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.events.append((self.path, self.headers.get("Authorization"), payload))
        self.server.waiting.set()
        self.server.release.wait(6)
        wire = (b'data: {"choices":[{"index":0,"delta":{"content":"private-result"},"finish_reason":null}]}\n\n'
                b'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\ndata: [DONE]\n\n')
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)
        except (BrokenPipeError, ConnectionResetError):
            pass


def main(base, stack):
    root = base / "identity"
    root.mkdir(mode=0o700)
    user = os.fsencode(root)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture)
    server.events = []
    server.release, server.waiting = threading.Event(), threading.Event()
    server.release.set()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    stack.callback(server.server_close)
    stack.callback(server.shutdown)
    catalog = sdk.dc_identity_open(user)
    assert catalog
    stack.callback(sdk.dc_identity_close, catalog)
    owner = sdk.dc_open(user)
    assert owner
    stack.callback(sdk.dc_close, owner)
    assert sdk.dc_bind_identity(owner, b"local")
    epoch = next(r["epoch"] for r in data(sdk.dc_identity_request(catalog, encode(dict(op="list")))) if r["selected"])
    assert sdk.dc_add_chat(owner, b"chat", b"private-history", b"")

    def request(op, **values):
        return data(sdk.dc_workspace_request(owner, encode(dict(op=op, **values))))

    profile = dict(id="fixture", name="Fixture", endpoint=f"http://127.0.0.1:{server.server_port}/v1",
                   model="fixture", protocolName="chat", maxOutput=256, authentication="auto",
                   credentialRevision=1, contextLimit=8192, contextBudget=8192)
    request("config.save", revision=0, models=[profile], providers=[])
    config = request("config.model", id="fixture", revision=1)
    config.pop("system_prompt", None)
    sql = stack.enter_context(closing(connect(root / "conversations.sqlite")))
    # 只构造自有工作台的交接现场。调度、领取、凭据注入、传输和终态由真实 C 服务处理。
    with sql:
        sql.execute("INSERT INTO extension_versions(source,package,version,digest,manifest,path,files) "
                    "VALUES('owned','dsh-project-manager','owned','owned','{}',?,'[]')", (str(base),))
        sql.execute("INSERT INTO extension_bindings(source,package,version,enabled,runtime_instance) "
                    "VALUES('owned','dsh-project-manager','owned',1,'owned')")

    def enqueue(n):
        call, job = f"{n:032x}", f"{n + 100:032x}"
        with sql:
            sql.execute("INSERT INTO extension_calls(id,source,package,version,method,args_hash,status) "
                        "VALUES(?,'owned','dsh-project-manager','owned','http','owned','running')", (call,))
            sql.execute("INSERT INTO extension_native_scopes(call,instance,chat,surface,operation) "
                        "VALUES(?,'owned','chat','','none')", (call,))
            sql.execute("INSERT INTO extension_native_effects(call,sequence,method,args_hash,status) "
                        "VALUES(?,1,'helper.submit','owned','reported')", (call,))
            sql.execute("INSERT INTO extension_requests(id,call,source,package,version,instance,surface,chat) "
                        "VALUES(?,?,'owned','dsh-project-manager','owned','owned','','chat')", (call, call))
            sql.execute("INSERT INTO model_helper_plans(call,model,revision,config,input,session,effort,state) "
                        "VALUES(?,'fixture',1,?,'private-task','chat','','handed_off')", (call, json.dumps(config)))
            sql.execute("INSERT INTO model_helper_jobs(id,call,sequence,attempt,tokens,effort) VALUES(?,?,1,1,256,'')",
                        (job, call))
        return job

    def read(*args, code=0):
        out = invoke(root, "--identity", "local", "--json", *args, code=code)
        assert "private-" not in json.dumps(out)
        return out

    def show(job):
        return read("helper-show", job)["helper"]["state"]

    first, second = enqueue(1), enqueue(2)
    assert {j["id"] for j in read("helper-list")["helpers"]} == {first, second}
    invoke(root, "--identity", "other", "--json", "helper-list", code=69)
    read("helper-show", "bad", code=64)
    missing = read("helper-show", "f"*32, code=1)
    assert missing["status"] == "error" and "helper" not in missing
    print("PASS helper-show ffffffffffffffffffffffffffffffff returns 1 without a row")
    read("--revision", "1", "helper-run", first, code=64)
    assert not server.events
    print("PASS identity, read-only pending, missing request, non-terminal refusal")

    host = service.dc_native_service_open_modes(user, 0, 1)
    assert host
    stack.callback(service.dc_native_service_close, host)
    assert service.dc_native_service_set_inbox(host, owner, sdk.dc_desktop_command_inbox)
    assert service.dc_native_service_catalog(host, encode(dict(models=[], projects=[])), 1)

    def control(job, action, handle=None, code=0, revision=1, decline=False, prompt=True):
        command = [cli, "--desktop-data", str(root), "--identity", "local", "--json",
                   "--revision", str(revision), "helper-" + action, job]
        assert not service.dc_owner_take_helper(host)
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(command, cwd=base, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as child:
                try:
                    if prompt:
                        seen = b""
                        while b"[y/N]" not in seen:
                            assert master in select.select([master, child.stdout], [], [], 5)[0], seen
                            seen += os.read(master, 2048)
                        assert job.encode() in seen and b"Identity local" in seen and b"private-" not in seen
                        # 固定合成任务只回答本次宿主操作，不提供模型工具审批回调。
                        os.write(master, b"no\n" if decline else b"yes\n")
                    if handle:
                        deadline = time.monotonic() + 4
                        while time.monotonic() < deadline and child.poll() is None:
                            msg = service.dc_owner_take_helper(host)
                            if msg:
                                assert take(msg) == dict(identity="local", epoch=epoch, revision=1, action=action, id=job)
                                handle(job)
                                break
                            time.sleep(.01)
                        else:
                            raise AssertionError(("no host request", child.poll(), child.stdout.read() if child.poll() is not None else None))
                    output = child.communicate(timeout=6)[0]
                    assert child.returncode == code and b"private-" not in output, (child.returncode, output)
                    assert not service.dc_owner_take_helper(host)
                    return json.loads(output)
                finally:
                    if child.poll() is None:
                        child.terminate()
        finally:
            os.close(master)
            os.close(slave)

    def cancel(job):
        assert sdk.dc_helper_cancel(owner, job.encode(), 1)

    def run(job, secret=b"private-synthetic"):
        worker = sdk.dc_open_agent_worker(owner)
        assert worker
        try:
            return take(sdk.dc_helper_execute(worker, job.encode(), 1, secret, None))
        finally:
            sdk.dc_close(worker)

    control(first, "run", code=1, revision=2, prompt=False)
    control(first, "run", code=1, decline=True)
    control(second, "cancel", code=1, decline=True)
    assert not server.events
    assert control(second, "cancel", cancel)["helper"]["state"] == "cancelled"
    control(second, "cancel", code=1, prompt=False)
    assert control(first, "run", run)["helper"]["state"] == "reported"
    control(first, "run", code=1, prompt=False)
    control(first, "cancel", code=1, prompt=False)
    assert show(first) == "reported" and not run(first)["ok"]
    assert len(server.events) == 1
    path, header, body = server.events[0]
    assert path == "/v1/chat/completions" and header == "Bearer private-synthetic"
    assert not body.get("tools") and not body.get("tool_choice") and len(body["messages"]) == 2
    assert "private-history" not in str(body) and "private-task" in body["messages"][1]["content"]
    print("PASS fresh review, exact ID and revision, real HTTP, no tools, no repeated dispatch or false cancellation")
    third = enqueue(3)
    assert control(third, "run", lambda job: run(job, b""))["helper"]["state"] == "failed"
    assert len(server.events) == 1
    fourth = enqueue(4)
    server.release.clear()
    server.waiting.clear()
    results = []
    worker = sdk.dc_open_agent_worker(owner)
    assert worker

    def start(job):
        thread.start()
        assert server.waiting.wait(4)

    thread = threading.Thread(target=lambda: results.append(take(
        sdk.dc_helper_execute(worker, fourth.encode(), 1, b"private-synthetic", None))))
    try:
        assert control(fourth, "run", start)["helper"]["state"] == "running"
        assert control(fourth, "cancel", cancel)["helper"]["state"] in ("cancel_requested", "cancelled")
    finally:
        server.release.set()
        if thread.ident:
            thread.join(22)
            assert not thread.is_alive()
        sdk.dc_close(worker)
    receipt = sql.execute("SELECT state,length(text) FROM model_helper_jobs WHERE id=?", (fourth,)).fetchone()
    assert results and show(fourth) == "cancelled" and len(server.events) == 2, (receipt, len(server.events))
    assert receipt == ("cancelled", 0), receipt
    last = enqueue(5)
    service.dc_native_service_drain(host)
    control(last, "run", code=69)
    assert show(last) == "queued" and len(server.events) == 2
    print("PASS missing credential, in-flight cancellation settled, draining rejects new work without startup recovery")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="d07-") as tmp, ExitStack() as stack:
        main(Path(tmp).resolve(), stack)
