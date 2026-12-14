#!/usr/bin/env python3
"""macOS Desktop permission switching with owned files and a scripted loopback model."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
from queue import Queue
from time import monotonic, sleep
import sqlite3
import subprocess
import sys
import tempfile
from threading import Event, Thread

library = str(Path(sys.argv[1]).resolve())
baseline = sys.argv[2:] == ["--baseline"]
lib = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
EventHook = C.CFUNCTYPE(None, P, S, S)
ApproveHook = C.CFUNCTYPE(I, P, S, S)
CancelHook = C.CFUNCTYPE(I, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", EventHook), ("approve", ApproveHook),
                ("cancelled", CancelHook)]


def bind(name, args, result):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result


for name, args, result in [
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], I), ("dc_open_chat_worker", [P, S], P),
    ("dc_workspace_request", [P, S], P),
    ("dc_run_message_with_inbox_knowledge", [P, S, S, S, P, S, S, P, P, S, P], P),
]:
    bind(name, args, result)
if not baseline:
    bind("dc_live_permissions_open", [], P)
    bind("dc_live_permissions_close", [P], None)
    bind("dc_live_permissions_set", [P, S], I)
    bind("dc_live_permissions_get", [P], S)
    bind("dc_run_message_with_live_permissions", [P, S, S, S, P, S, S, P, P, S, P, P], P)


def decode(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def request(owner, op, chat, **fields):
    return decode(lib.dc_workspace_request(owner, json.dumps(dict(op=op, chat=chat, **fields)).encode()))


def execute(worker, chat, config, prompt, hooks, control=None):
    args = (worker, chat, config, prompt, C.byref(hooks), b"", None, None, None, None, None)
    if control is not None:
        return decode(lib.dc_run_message_with_live_permissions(*args, control))
    return decode(lib.dc_run_message_with_inbox_knowledge(*args))


def write(path):
    return ("write_file", dict(path=path, text="owned:" + path, expected_sha256="new"))


scripts = {}
model_requests = []
native_markers = None


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        message = request["messages"][-1]
        model_requests.append(message)
        if message["role"] == "user" and message["content"] in scripts:
            prompt = message["content"]
            if native_markers is not None:
                (native_markers / (prompt + ".held")).touch()
                deadline = monotonic() + 15
                while not (native_markers / (prompt + ".release")).exists() and monotonic() < deadline:
                    sleep(0.02)
            calls = [dict(id=f"owned-{i}", type="function",
                          function=dict(name=name, arguments=json.dumps(args)))
                     for i, (name, args) in enumerate(scripts[prompt])]
            reply = dict(role="assistant", content=None, tool_calls=calls)
        else:
            reply = dict(role="assistant", content="fixture settled")
        finish = "tool_calls" if "tool_calls" in reply else "stop"
        if request.get("stream"):
            for index, call in enumerate(reply.get("tool_calls", [])):
                call["index"] = index
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            chunk = dict(choices=[dict(index=0, delta=reply, finish_reason=finish)])
            self.wfile.write(b"data: " + json.dumps(chunk).encode() + b"\n\ndata: [DONE]\n\n")
            return
        data = json.dumps(dict(choices=[dict(message=reply, finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def grant_rows(db, chat):
    with sqlite3.connect(f"file:{db}?mode=ro", uri=True) as sql:
        return [(tool, json.loads(args), allowed, status) for tool, args, allowed, status in
                sql.execute("SELECT tool,args,allowed,status FROM grant_records WHERE chat=? ORDER BY id", (chat,))]


def crash_child(state, config):
    owner = lib.dc_open(os.fsencode(state))
    worker = lib.dc_open_chat_worker(owner, b"cold")
    control = lib.dc_live_permissions_open()

    @EventHook
    def event(_, name, __):
        if name == b"permissions.live" and lib.dc_live_permissions_get(control):
            if lib.dc_live_permissions_get(control) != b"full-access" or not lib.dc_live_permissions_set(control, b"request"):
                os._exit(78)

    @ApproveHook
    def die(*_):
        os._exit(79)

    execute(worker, b"cold", config.encode(), b"cold", Hooks(None, event, die, CancelHook()), control)
    raise SystemExit(77)


def validate(root, config):
    state = root / "state"
    state.mkdir(mode=0o700)
    db = state / "conversations.sqlite"
    owner = lib.dc_open(os.fsencode(state))
    assert owner

    def chat(name, mode, bound=True, project_policy=None):
        work = root / name
        work.mkdir()
        if project_policy:
            project = dict(op="projects.create", id=name, name=name, path=str(work), model="fixture",
                           policy=project_policy, instructions="", context=[])
            assert decode(lib.dc_workspace_request(owner, json.dumps(project).encode()))["ok"]
        assert lib.dc_add_chat(owner, name.encode(), name.encode(), (os.fsencode(work) if bound else b""))
        assert request(owner, "permissions.set", name, mode=mode)["ok"]
        return work

    def live(name, mode, calls, switch_on_start=None, bound=True, project_policy=None):
        work = chat(name, mode, bound, project_policy)
        scripts[name] = calls
        worker = lib.dc_open_chat_worker(owner, name.encode())
        assert worker
        control = None if baseline else lib.dc_live_permissions_open()
        incoming, outgoing = Queue(), Queue()
        answer, result, stopped = Queue(), Queue(), Event()
        if control:
            assert lib.dc_live_permissions_get(control) is None
            assert not lib.dc_live_permissions_set(control, b"agent")
            assert not lib.dc_run_message_with_live_permissions(
                worker, b"another-chat", config, name.encode(), None, b"", None, None,
                None, None, None, control)

        @EventHook
        def event(_, topic, __):
            if topic == b"permissions.live":
                mode = lib.dc_live_permissions_get(control)
                incoming.put(mode)
                if mode:
                    answer.get(timeout=12)

        @ApproveHook
        def approve(_, tool, args):
            outgoing.put((tool.decode(), json.loads(args)))
            return answer.get(timeout=12)

        @CancelHook
        def cancelled(_):
            return stopped.is_set()

        hooks = Hooks(None, event, approve, cancelled)
        thread = Thread(target=lambda: result.put(execute(worker, name.encode(), config,
                                                           name.encode(), hooks, control)))
        thread.start()
        if control:
            assert incoming.get(timeout=12) == mode.encode()
            if switch_on_start:
                assert lib.dc_live_permissions_set(control, switch_on_start.encode())
            assert not lib.dc_live_permissions_set(control, b"unsafe")
            answer.put(1)

        def finish(status):
            thread.join(15)
            assert not thread.is_alive(), name
            outcome = result.get(timeout=1)
            assert outcome["status"] == status, (name, outcome)
            assert outgoing.empty(), name
            if control:
                assert incoming.get(timeout=1) is None
                assert lib.dc_live_permissions_get(control) is None
                assert not lib.dc_live_permissions_set(control, b"full-access")
                lib.dc_live_permissions_close(control)
            lib.dc_close(worker)
            assert request(owner, "permissions.get", name)["data"]["mode"] == mode
            return outcome

        return work, control, outgoing, answer, stopped, finish

    work, control, review, answer, stopped, finish = live(
        "batch", "request", [write("one.txt"), write("two.txt"), write("three.txt")])
    assert review.get(timeout=12) == write("one.txt")
    assert request(owner, "permissions.set", "batch", mode="agent")["error"] == "active_turn"
    if baseline:
        answer.put(1)
        assert review.get(timeout=12) == write("two.txt")
        assert not (work / "two.txt").exists()
        answer.put(0)
        finish("denied")
        lib.dc_close(owner)
        print("BASELINE 60f6446: active setter rejected; second call still requires review")
        return

    assert lib.dc_live_permissions_set(control, b"agent")
    assert grant_rows(db, "batch") == [(*write("one.txt"), 0, "awaiting")]
    assert not list(work.iterdir())
    answer.put(1)
    finish("completed")
    for name in ["one.txt", "two.txt", "three.txt"]:
        assert (work / name).read_text() == "owned:" + name
    assert grant_rows(db, "batch") == [
        (*write(name), 1, "expired") for name in ["one.txt", "two.txt", "three.txt"]]
    print("PASS request → agent within one tool batch; pending grant requires its original answer")

    for name, stop in [("denied", False), ("stopped", True)]:
        work, control, review, answer, stopped, finish = live(name, "agent", [write("never.txt")], "request")
        assert review.get(timeout=12) == write("never.txt")
        assert lib.dc_live_permissions_set(control, b"full-access")
        if stop:
            stopped.set()
        answer.put(int(stop))
        finish("cancelled" if stop else "denied")
        assert not list(work.iterdir())
        assert grant_rows(db, name) == [(*write("never.txt"), 0, "interrupted" if stop else "denied")]
    print("PASS agent → request downgrade, denial and Stop while pending after switch to full-access")

    shell = ("shell", dict(command="printf owned > never.txt"))
    # This independent Python SDK host has no configured command executor.
    # Preflight must report not_executed without issuing an approval/grant.
    # The fixture's final text completes the turn, not the unavailable command.
    for mode in ["agent", "full-access"]:
        first_message = len(model_requests)
        work, _, review, _, _, finish = live(f"shell-{mode}", "request", [shell], mode)
        outcome = finish("completed")
        assert outcome["text"] == "fixture settled", outcome
        observations = [row for row in model_requests[first_message:] if row["role"] == "tool"]
        assert len(observations) == 1, observations
        observation, = observations
        assert observation["tool_call_id"] == "owned-0", observation
        assert observation.get("_dunlin_observation") == "not_executed", observation
        assert observation["content"].startswith("Tool not executed. Command executor unavailable. "), observation
        assert "启用本机执行器" in observation["content"], observation
        assert review.empty() and grant_rows(db, f"shell-{mode}") == []
        assert not list(work.iterdir())
    print("PASS both unavailable-executor modes: paired not_executed receipt, zero review/grants/effects")
    for policy in ["readOnly", "noTools"]:
        work, _, _, _, _, finish = live(policy, "request", [write("blocked.txt")], "full-access",
                                         project_policy=policy)
        finish("failed")
        assert not list(work.iterdir()) and not grant_rows(db, policy)
    first_message = len(model_requests)
    work, _, review, _, _, finish = live("escape", "request", [write("../blocked.txt")], "full-access")
    # Invalid workspace arguments produce a correction receipt, not a terminal
    # failure. The original invalid proposal must remain completely unexecuted.
    outcome = finish("completed")
    assert outcome["text"] == "fixture settled", outcome
    observations = [row for row in model_requests[first_message:] if row["role"] == "tool"]
    assert len(observations) == 1, observations
    observation, = observations
    assert observation["tool_call_id"] == "owned-0", observation
    assert observation["content"].startswith("Invalid arguments. path must stay within the bound working folder"), observation
    assert "This tool did not run." in observation["content"], observation
    assert review.empty() and grant_rows(db, "escape") == []
    assert not list(work.iterdir())
    assert not (root / "blocked.txt").exists() and not grant_rows(db, "escape")
    print("PASS path escape: paired correction receipt, zero review/grants/workspace or escaped writes")
    external = root / "external.txt"
    external.write_text("owned reserved path secret")
    _, _, review, answer, _, finish = live(
        "path-consent", "request", [("read_file", dict(path=str(external)))], "full-access", bound=False)
    exact = ("temporary_path_access", dict(path=str(external), scope="file", access="read"))
    assert review.get(timeout=12) == exact
    answer.put(0)
    finish("completed")
    assert grant_rows(db, "path-consent") == [(*exact, 0, "denied")]
    assert "owned reserved path secret" not in json.dumps(model_requests)
    print("PASS full-access skips ordinary review, preserves guest, project, path and temporary consent boundaries")

    cold = chat("cold", "full-access")
    scripts["cold"] = [write("cold.txt")]
    lib.dc_close(owner)
    proc = subprocess.run([sys.executable, "-B", __file__, library, "--crash", str(state), config.decode()],
                          timeout=20)
    assert proc.returncode == 79, proc.returncode
    assert not list(cold.iterdir())
    assert grant_rows(db, "cold") == [(*write("cold.txt"), 0, "awaiting")]
    owner = lib.dc_open(os.fsencode(state))
    worker = lib.dc_open_chat_worker(owner, b"cold")
    resumed = []
    before = len(model_requests)

    @ApproveHook
    def deny(_, name, args):
        resumed.append((name.decode(), json.loads(args)))
        return 0

    outcome = execute(worker, b"cold", config, None, Hooks(None, EventHook(), deny, CancelHook()))
    assert outcome["status"] == "denied", outcome
    assert resumed == [write("cold.txt")] and not list(cold.iterdir()) and len(model_requests) == before
    assert grant_rows(db, "cold") == [
        (*write("cold.txt"), 0, "interrupted"), (*write("cold.txt"), 0, "denied")]
    lib.dc_close(worker)

    # Fault the paired result commit after a live-auto-approved effect.
    with sqlite3.connect(db) as sql:
        sql.execute("""CREATE TRIGGER owned_live_commit_failure BEFORE UPDATE OF state ON chats
          WHEN NEW.id='unknown' AND json_array_length(json_extract(NEW.state,'$.messages'))>=3
          BEGIN SELECT RAISE(ABORT,'owned fixture failure'); END""")
    work, _, _, _, _, finish = live("unknown", "request", [write("once.txt")], "full-access")
    finish("unknown")
    file = work / "once.txt"
    stat = file.stat()
    assert file.read_text() == "owned:once.txt"
    with sqlite3.connect(db) as sql:
        sql.execute("DROP TRIGGER owned_live_commit_failure")
    assert request(owner, "recovery.inspect", "unknown")["data"]["pending"] == "owned-0"
    worker = lib.dc_open_chat_worker(owner, b"unknown")
    before = len(model_requests)
    resumed.clear()
    outcome = execute(worker, b"unknown", config, None, Hooks(None, EventHook(), deny, CancelHook()))
    assert outcome["status"] == "unknown", outcome
    assert not resumed and len(model_requests) == before
    assert (file.stat().st_ino, file.stat().st_mtime_ns) == (stat.st_ino, stat.st_mtime_ns)
    lib.dc_close(worker)
    lib.dc_close(owner)
    print("PASS cold downgrade requires fresh approval; durable unknown effect remains undispatched")


def validate_native(root, config, executable):
    global native_markers
    data = root / "native"
    data.mkdir(mode=0o700)
    bind("dc_identity_open", [S], P)
    bind("dc_identity_request", [P, S], P)
    bind("dc_identity_close", [P], None)
    catalog = lib.dc_identity_open(os.fsencode(data))
    assert catalog
    identities = decode(lib.dc_identity_request(catalog, b'{"op":"list"}'))["data"]
    identity = next(row["directory"] for row in identities if row["selected"])
    lib.dc_identity_close(catalog)
    owner = lib.dc_open(os.fsencode(identity))
    assert owner
    model = dict(id="owned-model", name="Owned fixture", endpoint=json.loads(config)["base_url"],
                 model="fixture", protocolName="chat", maxOutput=256, authentication="none")
    assert decode(lib.dc_workspace_request(owner, json.dumps(dict(op="config.save", revision=0,
                  providers=[], models=[model])).encode()))["ok"]
    for name in ["alpha", "beta"]:
        folder = root / name
        folder.mkdir()
        assert lib.dc_add_chat(owner, name.encode(), name.encode(), os.fsencode(folder))
        change = dict(op="chats.update", id=name, field="model", value="owned-model")
        assert decode(lib.dc_workspace_request(owner, json.dumps(change).encode()))["ok"]
        scripts[name] = [write(name + ".txt")]
    scripts["again"] = [write("again.txt")]
    lib.dc_close(owner)
    native_markers = root
    subprocess.run([executable, str(root), "--data-dir", str(data)], check=True, timeout=45,
                   env=dict(os.environ, CFFIXED_USER_HOME=os.environ["HOME"]))
    db = Path(identity) / "conversations.sqlite"
    for chat, files in [("alpha", ["alpha.txt", "again.txt"]), ("beta", ["beta.txt"])]:
        assert grant_rows(db, chat) == [(*write(name), 1, "expired") for name in files]
        for name in files:
            assert (root / chat / name).read_text() == "owned:" + name
    print("PASS macOS production WorkspaceStore worker produced three owned file receipts")


if __name__ == "__main__":
    if sys.argv[2:3] == ["--crash"]:
        crash_child(*sys.argv[3:])
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
    Thread(target=server.serve_forever, daemon=True).start()
    config = json.dumps(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                             protocol="chat", stream=False, desktop_tools="ask")).encode()
    try:
        with tempfile.TemporaryDirectory(prefix="dunlin-live-permission-") as scratch:
            root = Path(scratch).resolve()
            home = root / "home"
            home.mkdir(mode=0o700)
            os.environ["HOME"] = str(home)
            if sys.argv[2:3] == ["--native"]:
                validate_native(root, config, sys.argv[3])
            else:
                validate(root, config)
    finally:
        server.shutdown()
        server.server_close()
