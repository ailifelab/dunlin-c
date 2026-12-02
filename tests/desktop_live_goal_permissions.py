"""Foreground macOS Goal round permissions through Desktop and its native store."""
import ctypes as C
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Thread
from time import monotonic, sleep

from desktop_fixture_sqlite import isolated_sqlite
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer, tool
from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p
CHAT = "goal-fixture"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = request["messages"]
        index = max(i for i, message in enumerate(messages) if message["role"] == "user")
        prompt = messages[index]["content"]
        assert prompt.startswith("Continue the existing goal in round "), prompt
        number = int(prompt.split()[6])
        fresh = not any(message["role"] == "tool" for message in messages[index + 1:])
        self.server.calls.append((number, fresh))
        if fresh and self.server.native:
            marker = self.server.root / str(number)
            marker.with_suffix(".held").touch()
            deadline = monotonic() + 10
            while not marker.with_suffix(".release").exists() and monotonic() < deadline:
                sleep(0.02)
            assert marker.with_suffix(".release").exists()
        names = {1: ["first.txt", "second.txt"], 2: ["next.txt"]}[number] if fresh else []
        if self.server.native and number == 2:
            names = []
        calls = [tool("write_file", dict(path=name, text=name, expected_sha256="new"), f"write-{i}")
                 for i, name in enumerate(names)]
        message = dict(role="assistant", content=None, tool_calls=calls) if calls else {
            "role": "assistant", "content": "Owned round settled"}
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


def api(sdk, name, result, *args):
    fn = getattr(sdk.lib, name)
    fn.restype, fn.argtypes = result, args
    return fn


def drive(sdk, state, cfg, baseline, crash=False):
    owner = sdk.lib.dc_open(os.fsencode(state))
    assert owner
    common = (P, S, S, S, C.c_int64, P, S, P)
    ordinary = api(sdk, "dc_goal_continue_with_knowledge", P, *common)
    live = None if baseline else api(sdk, "dc_goal_continue_with_live_permissions", P, *common, P)
    open_control = api(sdk, "dc_live_permissions_open", P)
    close_control = api(sdk, "dc_live_permissions_close", None, P)
    get_mode = api(sdk, "dc_live_permissions_get", S, P)
    set_mode = api(sdk, "dc_live_permissions_set", C.c_int, P, S)
    approvals, events = [], []
    control = None
    stop_on_approval = stopped = False
    work = state.parent / "work"

    @EVENT
    def event(_, name, __):
        if name == b"permissions.live":
            events.append(get_mode(control))
            if crash and events[-1] == b"request":
                if set_mode(control, b"full-access") != 1:
                    os._exit(81)
        if crash and name == b"tool.post_execute":
            os._exit(73)

    @APPROVE
    def approve(_, name, args):
        nonlocal stopped
        path = json.loads(args)["path"]
        approvals.append((name, path, get_mode(control), (work / path).exists()))
        if path == "first.txt":
            # C is waiting for this callback's return. The switch cannot issue the file.
            switched = set_mode(control, b"agent")
            events.append((switched, (work / path).exists()))
            stopped = stop_on_approval
        return 1

    @CANCEL
    def cancelled(_):
        return int(stopped)

    hooks = Hooks(None, event, approve, cancelled)

    def run(goal, *, revision=None, config=cfg):
        nonlocal control
        control = open_control()
        assert control and get_mode(control) is None
        args = (owner, CHAT.encode(), wire(config), goal["id"].encode(),
                goal["revision"] if revision is None else revision, C.byref(hooks), b"", None)
        try:
            outcome = sdk.take(ordinary(*args) if baseline else live(*args, control))
            assert get_mode(control) is None and not set_mode(control, b"full-access")
            if not baseline:
                assert not live(*args, control), "Control accepted a second invocation"
            return outcome
        finally:
            close_control(control)

    def restart(objective):
        current = sdk.get(owner, "goal.get", chat=CHAT)
        sdk.get(owner, "goal.clear", chat=CHAT, id=current["id"], revision=current["revision"])
        return sdk.get(owner, "goal.create", chat=CHAT, objective=objective, maxGoalRounds=2)

    try:
        if crash:
            goal = sdk.get(owner, "goal.get", chat=CHAT)
            goal = sdk.get(owner, "goal.resume", chat=CHAT, id=goal["id"], revision=goal["revision"])
            run(goal)
            raise AssertionError("Did not reach the post-dispatch process exit")
        goal = sdk.get(owner, "goal.create", chat=CHAT, objective="Owned live Goal", maxGoalRounds=2)
        assert run(goal, revision=goal["revision"] + 1)["error"] == "goal_stale_revision"
        assert not approvals and not events
        assert run(goal)["status"] == "completed"
        first = (b"write_file", "first.txt", None if baseline else b"request", False)
        assert approvals == ([first, (b"write_file", "second.txt", None, False)] if baseline else [first])
        assert events == ([(0, False)] if baseline else [b"request", (1, False), None])
        assert (work / "first.txt").read_text() == "first.txt"
        assert (work / "second.txt").read_text() == "second.txt"
        print("BASELINE Goal asked for both writes and switch was unavailable" if baseline else
              "PASS pending write waited for its answer and the next write used the live agent mode")

        assert run(goal)["status"] == "completed"
        assert approvals[-1] == (b"write_file", "next.txt", None if baseline else b"request", False)
        rows = sdk.get(owner, "goal.rounds", chat=CHAT)
        assert [(row["round"], row["status"], row["reason"]) for row in rows] == [
            (2, "completed", "round_budget"), (1, "completed", "continue")]
        assert sdk.get(owner, "permissions.get", chat=CHAT)["mode"] == "request"
        assert run(goal)["error"] == "goal_disarmed"
        print("PASS stale revision dispatched nothing, next round requested review, and budget stopped the Goal")

        goal = restart("Terminal review")
        events.clear()
        approvals.clear()
        # Forced terminal review takes precedence even on this opt-in entry.
        for name in ("first.txt", "second.txt"):
            (work / name).unlink()
        assert run(goal, config=dict(cfg, desktop_terminal_review=True))["status"] == "completed"
        assert events == [(0, False)] and [item[1] for item in approvals] == ["first.txt", "second.txt"]
        print("PASS forced terminal review retained both approvals")
        if not baseline:
            goal = restart("Stop during live review")
            for name in ("first.txt", "second.txt"):
                (work / name).unlink()
            stop_on_approval = True
            assert run(goal)["status"] == "cancelled"
            paused = sdk.get(owner, "goal.get", chat=CHAT)
            assert (paused["phase"], paused["activation"], paused["roundsStarted"]) == ("paused", "disarmed", 1)
            assert not (work / "first.txt").exists() and not (work / "second.txt").exists()
            print("PASS Stop while review is pending cancels the Goal round and issues neither write")
            restart("Cold Goal")
    finally:
        sdk.lib.dc_close(owner)


def seed(sdk, root, cfg, native):
    work, state = root / "work", root / "state"
    work.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    if native:
        catalog = sdk.lib.dc_identity_open(os.fsencode(state))
        assert catalog
        people = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))["data"]
        identity = Path(next(person["directory"] for person in people if person["selected"]))
        sdk.lib.dc_identity_close(catalog)
    else:
        identity = state
    owner = sdk.lib.dc_open(os.fsencode(identity))
    assert owner and sdk.lib.dc_add_chat(owner, CHAT.encode(), b"Owned Goal", os.fsencode(work))
    if native:
        sdk.get(owner, "config.save", revision=0, providers=[], models=[
            dict(id="profile", name="Owned", endpoint=cfg["base_url"], model="fixture",
                 protocolName="chat", maxOutput=256, authentication="none")])
        sdk.get(owner, "chats.update", id=CHAT, field="model", value="profile")
    sdk.lib.dc_close(owner)
    return state, identity


def cold_check(sdk, state, cfg, peer):
    cmd = [sys.executable, "-B", __file__, sys.argv[1], "--crash", str(state), json.dumps(cfg)]
    assert subprocess.run(cmd, timeout=20).returncode == 73
    file = state.parent / "work" / "first.txt"
    assert file.read_text() == "first.txt"
    before = file.stat()
    calls = list(peer.calls)
    owner = sdk.lib.dc_open(os.fsencode(state))
    assert owner
    try:
        goal = sdk.get(owner, "goal.get", chat=CHAT)
        assert goal["activation"] == "disarmed" and goal["roundsStarted"] == 1
        row = sdk.get(owner, "goal.rounds", chat=CHAT)[0]
        assert (row["status"], row["reason"]) == ("interrupted", "owner_recovered")
        with isolated_sqlite.connect(state / "conversations.sqlite") as db:
            checkpoint = json.loads(db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()[0])
            assert checkpoint["_dunlin_live_permission_recovery"] is True
        assert sdk.take(sdk.lib.dc_run(owner, CHAT.encode(), wire(cfg), None, None)) == {
            "status": "unknown", "error": "goal_round_recovery_required"}
        after = file.stat()
        assert calls == peer.calls and (before.st_ino, before.st_mtime_ns) == (after.st_ino, after.st_mtime_ns)
    finally:
        sdk.lib.dc_close(owner)
    print("PASS live-auto-approved dispatch survived owner loss with a recovery marker and zero replay")


def main(sdk, baseline, executable):
    with tempfile.TemporaryDirectory(prefix="dunlin-live-goal-") as scratch, ModelServer(("127.0.0.1", 0), Peer) as peer:
        peer.root = Path(scratch).resolve()
        peer.native = executable is not None
        peer.calls = []
        cfg = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                   protocol="chat", desktop_tools="ask", stream=False)
        state, identity = seed(sdk, peer.root, cfg, peer.native)
        Thread(target=peer.serve_forever, daemon=True).start()
        try:
            if executable:
                subprocess.run([executable, str(peer.root), "--data-dir", str(state)], check=True, timeout=40)
                for name in ("first.txt", "second.txt"):
                    assert (peer.root / "work" / name).read_text() == name
                assert peer.calls == [(1, True), (1, False), (2, True)], peer.calls
                print("PASS exact native Goal request order and two real file effects")
            else:
                drive(sdk, identity, cfg, baseline)
                expected = [(1, True), (1, False), (2, True), (2, False), (1, True), (1, False)]
                if not baseline:
                    expected.append((1, True))
                assert peer.calls == expected, peer.calls
                if not baseline:
                    cold_check(sdk, state, cfg, peer)
        finally:
            peer.shutdown()


if __name__ == "__main__":
    sdk = SDK(sys.argv[1])
    if sys.argv[2:3] == ["--crash"]:
        drive(sdk, Path(sys.argv[3]), json.loads(sys.argv[4]), baseline=False, crash=True)
    else:
        main(sdk, sys.argv[2:] == ["--baseline"], sys.argv[3] if sys.argv[2:3] == ["--native"] else None)
