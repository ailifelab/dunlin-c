#!/usr/bin/env python3
"""Exercise production queue admission and approval with an isolated loopback peer."""
import ctypes as C
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys
import tempfile
from threading import Event, Thread
from uuid import uuid4

from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire

sdk = SDK(sys.argv[1])
lib = sdk.lib
P, S = C.c_void_p, C.c_char_p
I = C.POINTER(C.c_int)
for name, parameters, result in [
    ("dc_chat_draft_request", [P, S], P), ("dc_open_chat_worker", [P, S], P),
    ("dc_live_permissions_open", [], P), ("dc_live_permissions_close", [P], None),
    ("dc_live_permissions_set", [P, S], C.c_int),
    ("dc_run_message_with_live_permissions", [P, S, S, S, P, S, S, I, P, S, P, P], P),
    ("dc_run_chat_followup", [P, S, S, S, S, S, P, S, I, P, S, P], P),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = parameters, result

EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)
CANCEL = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", EVENT), ("approve", APPROVE), ("cancelled", CANCEL)]


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        last = request["messages"][-1]["content"]
        if last == "Review this write.":
            action = dict(path="must-not-exist.txt", text="Owned synthetic exercise", expected_sha256="new")
            message = dict(role="assistant", content=None, tool_calls=[
                dict(id="explicit-review", type="function",
                     function=dict(name="write_file", arguments=json.dumps(action))),
            ])
            reason = "tool_calls"
        else:
            message, reason = dict(role="assistant", content="Owned fixture response."), "stop"
        raw = wire(dict(choices=[dict(message=message, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def take(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


with tempfile.TemporaryDirectory(prefix="desktop-followups-") as temp, \
        ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    root = Path(temp)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir()
    owner = lib.dc_open(bytes(state))
    assert owner
    for chat in (b"chat", b"other"):
        assert lib.dc_add_chat(owner, chat, chat, bytes(work))
        sdk.get(owner, "chats.update", id=chat.decode(), field="model", value="fixture")
    server.requests = []
    http = Thread(target=server.serve_forever)
    http.start()
    settings = wire(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                         protocol="chat", stream=False, desktop_auth="none", desktop_tools="ask"))

    def request(op, chat="chat", **kwargs):
        return take(lib.dc_chat_draft_request(owner, wire(dict(op=op, chat=chat, **kwargs))))

    def pending(chat="chat"):
        reply = request("chat.followups.list", chat=chat)
        assert reply["ok"], reply
        return reply["data"]

    def send(head, hooks=None, chat=b"chat"):
        worker = lib.dc_open_chat_worker(owner, chat)
        assert worker
        committed = C.c_int()
        try:
            result = take(lib.dc_run_chat_followup(
                worker, chat, b"fixture", head["id"].encode(), settings, head["text"].encode(),
                C.byref(hooks) if hooks else None, b"", C.byref(committed), None, None, None))
            return result["status"], committed.value
        finally:
            lib.dc_close(worker)

    entered, release = Event(), Event()
    source_runs = []

    @EVENT
    def event(_user, name, body):
        if name == b"chat.commit":
            source_runs.append(json.loads(body)["run"])

    @APPROVE
    def approve(_user, tool, _arguments):
        if tool == b"write_file":
            entered.set()
            release.wait(8)
        return 0

    hooks = Hooks(None, event, approve, CANCEL())
    active_worker = lib.dc_open_chat_worker(owner, b"chat")
    control = lib.dc_live_permissions_open()
    assert active_worker and control
    outcomes = []
    turn = Thread(target=lambda: outcomes.append(take(lib.dc_run_message_with_live_permissions(
        active_worker, b"chat", settings, b"Review this write.", C.byref(hooks), b"", None,
        None, None, None, None, control))))
    try:
        turn.start()
        assert entered.wait(8) and source_runs
        assert lib.dc_live_permissions_set(control, b"full-access")
        assert not (work / "must-not-exist.txt").exists()
        first = dict(id=str(uuid4()), text="First retained.")
        second = dict(id=str(uuid4()), text="Second retained.")
        assert request("chat.followups.enqueue", **first)["data"]["count"] == 1
        assert request("chat.followups.enqueue", **first)["data"]["count"] == 1
        assert request("chat.followups.enqueue", **dict(first, text="Different"))["error"] == "followup_submission_conflict"
        assert request("chat.followups.enqueue", **second)["data"]["count"] == 2
        assert pending("other")["count"] == 0
        assert send(first) == ("busy", 0)
        revision = request("plan.status")["data"]["revision"]
        assert not request("plan.setActive", run="0" * 64, revision=revision, enabled=True)["ok"]
        mode = request("plan.setActive", run=source_runs[-1], revision=revision, enabled=True)
        assert mode["ok"] and mode["data"]["wanted"] and not mode["data"]["active"], mode
        assert not request("plan.setActive", run=source_runs[-1], revision=revision, enabled=False)["ok"]
        release.set()
        turn.join(10)
        assert outcomes and outcomes[0]["status"] == "denied", outcomes
        assert len(server.requests) == 1 and not (work / "must-not-exist.txt").exists()
        assert not request("plan.setActive", run=source_runs[-1], revision=revision + 1, enabled=False)["ok"]
        print("PASS exact running Plan Mode CAS and live permissions leave the pending write independently denied")
        assert pending()["head"] == first
        assert send(second) == ("busy", 0)
        assert send(first, chat=b"other") == ("busy", 0)

        path = work / "retain-me.txt"
        path.write_text("Attachment stays staged.")
        sdk.get(owner, "attachments.queueFile", chat="chat", path=str(path), format="text")
        items = sdk.get(owner, "attachments.pendingList", chat="chat")

        db = isolated_sqlite.connect(state / "conversations.sqlite")
        try:
            db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
            db.create_function("dunlin_workspace_writer_v1", 0, lambda: 1)
            before = db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]
            db.execute("CREATE TRIGGER owned_append_fault BEFORE UPDATE OF canonical_seq ON chat_followups"
                       " BEGIN SELECT RAISE(ABORT,'owned fault between input and receipt');END")
            db.commit()
            assert send(first)[1] == 0 and len(server.requests) == 1
            assert db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0] == before
            assert pending()["head"] == first
            db.execute("DROP TRIGGER owned_append_fault")
            db.execute("UPDATE chats SET state=json_set(state,'$.active',json('true'),'$.pending','unknown-owned')"
                       " WHERE id='chat'")
            db.commit()
            assert send(first) == ("busy", 0) and len(server.requests) == 1 and pending()["count"] == 2
            db.execute("UPDATE chats SET state=? WHERE id='chat'", (before,))
            db.commit()
        finally:
            db.close()

        race_entered, race_release = Event(), Event()
        @EVENT
        def hold_admission(_user, name, _body):
            if name == b"turn.start":
                race_entered.set()
                race_release.wait(8)

        raced = []
        race_hooks = Hooks(None, hold_admission, APPROVE(), CANCEL())
        contender = Thread(target=lambda: raced.append(send(first, race_hooks)))
        contender.start()
        try:
            assert race_entered.wait(8)
            with isolated_sqlite.connect(state / "conversations.sqlite") as db:
                db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
                db.create_function("dunlin_workspace_writer_v1", 0, lambda: 1)
                db.execute("UPDATE chats SET state=state WHERE id='chat'")
                db.commit()
        finally:
            race_release.set()
            contender.join(10)
        assert raced and not raced[0][1] and len(server.requests) == 1 and pending()["head"] == first

        assert send(first) == ("completed", 1) and pending()["head"] == second
        assert send(first) == ("busy", 0)
        assert request("chat.followups.enqueue", **first)["data"]["count"] == 1
        assert send(second) == ("completed", 1) and pending()["count"] == 0
        assert len(server.requests) == 3
        assert [r["messages"][-1]["content"] for r in server.requests[-2:]] == [first["text"], second["text"]]
        assert all("Attachment stays staged" not in json.dumps(r) for r in server.requests[-2:])
        assert sdk.get(owner, "attachments.pendingList", chat="chat") == items
        with isolated_sqlite.connect(state / "conversations.sqlite") as db:
            rows = db.execute("SELECT id,canonical_seq,digest,body FROM chat_followups ORDER BY seq").fetchall()
            history = json.loads(db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])["messages"]
            assert len(rows) == 2, rows
            for (ident, seq, digest, body), expected in zip(rows, (first, second)):
                assert ident == expected["id"] and body is None
                assert digest == sha256(expected["text"].encode()).hexdigest()
                assert history[seq]["_dunlin_message_id"] == ident and history[seq]["content"] == expected["text"]
        print("PASS FIFO, exact scope, attachments retained, unknown blocked, atomic rollback, stale writer and no replay")
        if sys.platform == "darwin":
            for name, stop, rounds in (("steer-after-text", False, 2),
                                       ("steer-round-limit", False, 1), ("steer-stop", True, 1)):
                chat = name.encode()
                assert lib.dc_add_chat(owner, chat, chat, bytes(work))
                sdk.get(owner, "chats.update", id=name, field="model", value="fixture")
                worker = lib.dc_open_chat_worker(owner, chat)
                live = lib.dc_live_permissions_open()
                assert worker and live
                request_ready, release_request, stopping = Event(), Event(), Event()
                checkpoint, result = [], []

                @EVENT
                def hold_request(_user, topic, data):
                    if topic == b"chat.commit":
                        checkpoint.append(json.loads(data)["run"])
                    if topic == b"model.request":
                        request_ready.set()
                        release_request.wait(8)

                @CANCEL
                def cancellation(_user):
                    return stopping.is_set()

                controlled = Hooks(None, hold_request, APPROVE(), cancellation)
                config = json.loads(settings)
                config["max_rounds"] = rounds

                def run():
                    result.append(take(lib.dc_run_message_with_live_permissions(
                        worker, chat, wire(config), b"Review the next source.", C.byref(controlled),
                        b"", None, None, None, None, None, live)))

                running = Thread(target=run)
                running.start()
                try:
                    assert request_ready.wait(8) and checkpoint
                    queued = dict(id=str(uuid4()), text="Steering retained for the next turn.")
                    payload = dict(queued, steerRun=checkpoint[-1])
                    assert request("chat.followups.enqueue", chat=name, **payload)["ok"]
                    assert request("chat.followups.enqueue", chat=name, **payload)["data"]["count"] == 1
                    if stop:
                        stopping.set()
                finally:
                    release_request.set()
                    running.join(10)
                    assert not running.is_alive()
                    lib.dc_live_permissions_close(live)
                    lib.dc_close(worker)
                assert result[0]["status"] == ("cancelled" if stop else "completed"), result
                if rounds > 1:
                    assert pending(name)["count"] == 0
                    assert server.requests[-1]["messages"][-1]["content"] == queued["text"]
                    assert len(set(checkpoint)) == 1
                    assert send(queued, chat=chat) == ("busy", 0)
                    continue
                assert pending(name) == dict(count=1, head=queued)
                before = len(server.requests)
                assert send(queued, chat=chat) == ("completed", 1)
                assert len(server.requests) == before + 1 and pending(name)["count"] == 0
                assert server.requests[-1]["messages"][-1]["content"] == queued["text"]
                assert send(queued, chat=chat) == ("busy", 0)
            print("PASS steering after a text response stays in the same run; round limit and Stop keep the unsent item")
    finally:
        release.set()
        turn.join(10)
        lib.dc_live_permissions_close(control)
        lib.dc_close(active_worker)
        lib.dc_close(owner)
        server.shutdown()
        http.join()
