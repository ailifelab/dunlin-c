"""Owned worker, app, and local model fixtures for manual collaboration permissions."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Thread
from time import monotonic, sleep

from desktop_fixture_sqlite import isolated_sqlite
from desktop_live_goal_permissions import api, P, S
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer, tool
from desktop_skill_draft_management import SDK, wire
from http.server import BaseHTTPRequestHandler


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = request["messages"]
        index = max(i for i, message in enumerate(messages) if message["role"] == "user")
        task = messages[index]["content"]
        results = [m for m in messages[index + 1:] if m["role"] == "tool"]
        self.server.calls.append((task, len(results)))
        if self.server.native and not results and task == "manual":
            (self.server.root / "held").touch()
            deadline = monotonic() + 12
            while not (self.server.root / "release").exists() and monotonic() < deadline:
                sleep(.02)
            assert (self.server.root / "release").exists()
        specs = {
            "manual": [("write_file", dict(path="first.txt", text="first", expected_sha256="new")),
                       ("write_file", dict(path="second.txt", text="second", expected_sha256="new"))],
            "deny": [("write_file", dict(path="deny.txt", text="deny", expected_sha256="new"))],
            "crash": [("write_file", dict(path="crash.txt", text="crash", expected_sha256="new"))],
            "delegate": [("delegate_agent", dict(task="descendant"))],
            "descendant": [("write_file", dict(path="child.txt", text="child", expected_sha256="new"))],
            "queued": [("write_file", dict(path="queued.txt", text="queue", expected_sha256="new"))],
        }
        calls = [tool(name, args, f"owned-{i}") for i, (name, args) in enumerate(specs[task])] if not results else []
        message = dict(role="assistant", content=None, tool_calls=calls) if calls else dict(
            role="assistant", content="Owned task settled")
        reason = "tool_calls" if calls else "stop"
        if request.get("stream"):
            for i, call in enumerate(calls):
                call["index"] = i
            data = b"data: " + wire(dict(choices=[dict(index=0, delta=message, finish_reason=reason)]))
            data += b"\n\ndata: [DONE]\n\n"
        else:
            data = wire(dict(choices=[dict(message=message, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def seed(sdk, owner, root, port):
    work = root / "work"
    work.mkdir()
    model = dict(id="profile", name="Owned", endpoint=f"http://127.0.0.1:{port}/v1",
                 model="fixture", protocolName="chat", maxOutput=256, authentication="none")
    rev = sdk.get(owner, "config.save", revision=0, providers=[], models=[model])["revision"]
    sdk.get(owner, "projects.create", id="project", name="Owned project", path=str(work),
            instructions="", model="profile", policy="ask", context=[])
    for job in ("manual", "queued", "delegate", "deny", "crash"):
        sdk.get(owner, "agents.create", id=job, project="project", model="profile", task=job, revision=rev)
    cfg = sdk.get(owner, "config.model", id="profile", revision=rev)
    if sys.platform == "darwin":
        # 这里切换的是已声明的文件动作权限，默认 shell 另由原生命令测试核对。
        cfg["desktop_file_profile"] = "dsh-rc3"
    return wire(dict(cfg, stream=False, desktop_tools="ask"))


def drive(sdk, owner, root, cfg, baseline):
    worker = api(sdk, "dc_open_agent_worker", P, P)(owner)
    assert worker
    execute = api(sdk, "dc_agent_execute", P, P, S, S, S, P)
    manual = None if baseline else api(sdk, "dc_agent_execute_manual_with_live_permissions", P,
                                       P, S, S, S, C.c_int64, C.c_int64, S, S, P, P, P, P)
    new = api(sdk, "dc_live_permissions_open", P)
    close = api(sdk, "dc_live_permissions_close", None, P)
    get = api(sdk, "dc_live_permissions_get", S, P)
    set_mode = api(sdk, "dc_live_permissions_set", C.c_int, P, S)
    work = root / "work"
    observed, approvals, origins, switches = [], [], [], []
    control = new()
    assert control and not get(control)

    @EVENT
    def event(_, name, text):
        if name == b"permissions.live":
            observed.append((json.loads(text), get(control)))
            if observed[-1][0]["job"] == "delegate" and get(control):
                switches.append(set_mode(control, b"full-access"))
        if name == b"agent.approval":
            origins.append(json.loads(text))

    @APPROVE
    def approve(_, name, args):
        args = json.loads(args)
        path = args.get("path")
        approvals.append((name, path, get(control), origins[-1]["job"]))
        if path == "first.txt":
            switches.append(set_mode(control, b"agent"))
            switches.append(int((work / path).exists()))
            return 1
        return int(name == b"delegate_agent" or path == "second.txt")

    @CANCEL
    def cancelled(_):
        return 0

    hooks = Hooks(None, event, approve, cancelled)

    jobs = {j["id"]: j for j in sdk.get(owner, "agents.list")}

    def run(job, use_live, chat=None, project=b"project", seq=None, generation=None):
        key = job.encode()
        if use_live:
            offer = jobs[job]
            reply = manual(worker, key, chat or b"agent-" + key, project,
                           offer["sequence"] if seq is None else seq,
                           offer["generation"] if generation is None else generation, cfg, b"",
                           C.byref(hooks), None, None, control)
        else:
            reply = execute(worker, key, cfg, b"", C.byref(hooks))
        return sdk.take(reply)

    try:
        if not baseline:
            for args, expected in [({"chat": b"wrong-chat"}, "failed"),
                                   ({"project": b"wrong-project"}, "failed"),
                                   ({"seq": jobs["manual"]["sequence"] + 1}, "busy"),
                                   ({"generation": jobs["manual"]["generation"] + 1}, "busy")]:
                assert run("manual", True, **args)["status"] == expected
                assert not approvals and not observed and not get(control)
                close(control)
                control = new()
        outcome = run("manual", not baseline)
        assert outcome["status"] == "completed", outcome
        assert switches == ([0, 0] if baseline else [1, 0]), switches
        assert [a[1] for a in approvals] == (["first.txt", "second.txt"] if baseline else ["first.txt"]), approvals
        assert (work / "first.txt").read_text() == "first" and (work / "second.txt").read_text() == "second"
        assert not get(control) and not set_mode(control, b"full-access")
        if baseline:
            print("BASELINE manual worker rejected the switch while first write waited and asked again for the next write")
            return
        assert [mode for _, mode in observed] == [b"request", None], observed
        identity = observed[0][0]
        assert identity == observed[-1][0] and identity["generation"] > 0
        assert (identity["job"], identity["chat"], identity["project"]) == ("manual", "agent-manual", "project")
        assert not manual(worker, b"queued", b"agent-queued", b"project",
                          jobs["queued"]["sequence"], jobs["queued"]["generation"], cfg, b"",
                          C.byref(hooks), None, None, control)
        print("PASS exact claimed identity, one-shot control, separate pending approval, and automatic second write")

        observed.clear()
        approvals.clear()
        close(control)
        control = new()
        assert run("delegate", True)["status"] == "completed"
        assert len(observed) == 2 and switches[-1] == 1
        assert approvals[0] == (b"delegate_agent", None, b"full-access", "delegate")
        assert approvals[1][:3] == (b"write_file", "child.txt", b"full-access")
        assert approvals[1][3].startswith("child-") and not (work / "child.txt").exists()
        print("PASS delegation under complete access still needed explicit consent and same-worker child inherited no mode")

        observed.clear()
        approvals.clear()
        assert run("queued", False)["status"] == "denied"
        assert not observed and approvals == [(b"write_file", "queued.txt", None, "queued")]
        assert not (work / "queued.txt").exists()
        print("PASS queue path retained its own approval and performed no refused effect")
    finally:
        close(control)
        sdk.lib.dc_close(worker)


def crash_after_dispatch(sdk, state, cfg):
    owner = sdk.lib.dc_open(os.fsencode(state))
    worker = api(sdk, "dc_open_agent_worker", P, P)(owner)
    manual = api(sdk, "dc_agent_execute_manual_with_live_permissions", P,
                 P, S, S, S, C.c_int64, C.c_int64, S, S, P, P, P, P)
    control = api(sdk, "dc_live_permissions_open", P)()
    get = api(sdk, "dc_live_permissions_get", S, P)
    set_mode = api(sdk, "dc_live_permissions_set", C.c_int, P, S)
    job = next(j for j in sdk.get(owner, "agents.list") if j["id"] == "crash")

    @EVENT
    def event(_, name, __):
        if name == b"permissions.live" and get(control):
            if set_mode(control, b"full-access") != 1:
                os._exit(81)
        if name == b"tool.post_execute":
            os._exit(73)

    @APPROVE
    def approve(*_):
        os._exit(82)

    @CANCEL
    def cancelled(_):
        return 0

    hooks = Hooks(None, event, approve, cancelled)
    manual(worker, b"crash", b"agent-crash", b"project", job["sequence"], job["generation"],
           cfg, b"", C.byref(hooks), None, None, control)
    raise AssertionError("Did not reach the interruption point after file dispatch")


def check_cold_recovery(sdk, peer, state, cfg):
    command = [sys.executable, "-Bu", __file__, sys.argv[1], "--crash", str(state), cfg.decode()]
    assert subprocess.run(command, timeout=20).returncode == 73
    written = state.parent / "work/crash.txt"
    assert written.read_text() == "crash"
    before = written.stat()
    requests = list(peer.calls)
    owner = sdk.lib.dc_open(os.fsencode(state))
    assert owner
    try:
        job = next(j for j in sdk.get(owner, "agents.list") if j["id"] == "crash")
        assert job["state"] == "interrupted" and job["generation"] > 0, job
        with isolated_sqlite.connect(state / "conversations.sqlite") as db:
            state_json, = db.execute("SELECT state FROM chats WHERE id='agent-crash'").fetchone()
            checkpoint = json.loads(state_json)
            assert checkpoint["_dunlin_live_permission_recovery"] is True, checkpoint
        outcome = sdk.take(sdk.lib.dc_run(owner, b"agent-crash", cfg, None, None))
        assert outcome["status"] == "unknown", outcome
        after = written.stat()
        assert requests == peer.calls and (before.st_ino, before.st_mtime_ns) == (after.st_ino, after.st_mtime_ns)
    finally:
        sdk.lib.dc_close(owner)
    print("PASS cold owner recovery retained the interrupted job and unknown write without replay")


def main():
    sdk = SDK(sys.argv[1])
    if sys.argv[2:3] == ["--crash"]:
        crash_after_dispatch(sdk, Path(sys.argv[3]), sys.argv[4].encode())
        return
    baseline = sys.argv[2:] == ["--baseline"]
    executable = sys.argv[3] if sys.argv[2:3] == ["--native"] else None
    with tempfile.TemporaryDirectory(prefix="dunlin-live-collaboration-") as directory, \
         ModelServer(("127.0.0.1", 0), Peer) as peer:
        root = Path(directory).resolve()
        peer.calls, peer.root, peer.native = [], root, executable is not None
        state = root / "state"
        state.mkdir(mode=0o700)
        identity = state
        if executable:
            catalog = sdk.lib.dc_identity_open(os.fsencode(state))
            assert catalog
            people = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))["data"]
            identity = Path(next(person["directory"] for person in people if person["selected"]))
            sdk.lib.dc_identity_close(catalog)
        owner = sdk.lib.dc_open(os.fsencode(identity))
        assert owner
        Thread(target=peer.serve_forever, daemon=True).start()
        try:
            cfg = seed(sdk, owner, root, peer.server_port)
            if executable:
                sdk.lib.dc_close(owner)
                owner = None
                subprocess.run([executable, str(root), "--data-dir", str(state)], check=True, timeout=50)
                assert peer.calls == [("manual", 0), ("manual", 2), ("deny", 0)], peer.calls
                assert (root / "work/first.txt").read_text() == "first"
                assert (root / "work/second.txt").read_text() == "second"
                assert not (root / "work/deny.txt").exists()
                print("PASS native explicit approval, two exact loopback file effects and separate refusal")
            else:
                drive(sdk, owner, root, cfg, baseline)
                expected = [("manual", 0), ("manual", 2)]
                if not baseline:
                    expected += [("delegate", 0), ("descendant", 0), ("delegate", 1), ("queued", 0)]
                assert peer.calls == expected, peer.calls
                if not baseline:
                    sdk.lib.dc_close(owner)
                    owner = None
                    check_cold_recovery(sdk, peer, state, cfg)
        finally:
            if owner:
                sdk.lib.dc_close(owner)
            peer.shutdown()


if __name__ == "__main__":
    main()
