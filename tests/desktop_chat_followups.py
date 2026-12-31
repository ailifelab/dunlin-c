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
    ("dc_bind_identity", [P, S], C.c_int), ("dc_transcript_restore", [P, S, S, S], C.c_int),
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
            assert "write_file" in [tool["function"]["name"] for tool in request["tools"]]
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
    settings = wire(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                         protocol="chat", stream=False, desktop_auth="none", desktop_tools="ask"))

    def request(op, chat="chat", **kwargs):
        return take(lib.dc_chat_draft_request(owner, wire(dict(op=op, chat=chat, **kwargs))))

    def pending(chat="chat"):
        reply = request("chat.followups.list", chat=chat)
        assert reply["ok"], reply
        return reply["data"]

    def send(head, hooks=None, chat=b"chat", config=None):
        worker = lib.dc_open_chat_worker(owner, chat)
        assert worker
        committed = C.c_int()
        try:
            result = take(lib.dc_run_chat_followup(
                worker, chat, b"fixture", head["id"].encode(), settings if config is None else config, head["text"].encode(),
                C.byref(hooks) if hooks else None, b"", C.byref(committed), None, None, None))
            return result["status"], committed.value
        finally:
            lib.dc_close(worker)


    cold_chat = b"cold-empty-snapshot"
    assert lib.dc_add_chat(owner, cold_chat, cold_chat, bytes(work))
    sdk.get(owner, "chats.update", id=cold_chat.decode(), field="model", value="fixture")
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        assert db.execute("SELECT 1 FROM sqlite_master WHERE name='attachment_drafts'").fetchone() is None
    empty = sdk.get(owner, "attachments.pendingList", chat=cold_chat.decode())
    cold_text = dict(id="dddddddd-dddd-4ddd-addd-dddddddddddd", text="Cold text.",
                     attachmentRevision=empty["revision"], attachmentIDs=[])
    assert request("chat.followups.enqueue", chat=cold_chat.decode(), **cold_text)["ok"]
    assert pending(cold_chat.decode())["head"]["text"] == cold_text["text"]

    cleanup_chat = b"cross-connection-cleanup"
    assert lib.dc_add_chat(owner, cleanup_chat, cleanup_chat, bytes(work))
    worker = lib.dc_open_chat_worker(owner, cleanup_chat)
    assert worker
    cleanup_file = work / "cross-connection-private.txt"
    cleanup_file.write_text("Only the frozen draft references this resource.")
    try:
        single = sdk.get(worker, "attachments.stageFile", chat=cleanup_chat.decode(),
                         path=str(cleanup_file), format="text")
        staged = sdk.get(worker, "attachments.pendingList", chat=cleanup_chat.decode())
        assert staged["singleID"] == single["id"]
    finally:
        lib.dc_close(worker)
    cleanup_item = dict(id=str(uuid4()), text="", attachmentRevision=staged["revision"],
                        attachmentIDs=[single["id"]])
    assert request("chat.followups.enqueue", chat=cleanup_chat.decode(), **cleanup_item)["ok"]
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        scope = "followup:" + cleanup_chat.decode() + ":" + cleanup_item["id"]
        private_owner, = db.execute("SELECT owner FROM chat_attachment_queue WHERE chat=?", (scope,)).fetchone()
        assert private_owner.startswith("followup-single-")
        assert db.execute("SELECT 1 FROM attachment_drafts WHERE scope=1 AND owner=? AND id=?",
                          (private_owner, single["id"])).fetchone() == (1,)
        try:
            db.execute("UPDATE chat_followups SET canonical_seq=0,body=NULL WHERE chat=?",
                       (cleanup_chat.decode(),))
            raise AssertionError("legacy input commit replaced a frozen attachment")
        except isolated_sqlite.IntegrityError as error:
            assert "followup_attachment_binding_required" in str(error)
        db.rollback()
        db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
        db.create_function("dunlin_workspace_writer_v1", 0, lambda: 1)
        try:
            db.execute("DELETE FROM chats WHERE id=?", (cleanup_chat.decode(),))
            raise AssertionError("legacy chat deletion left a frozen attachment")
        except isolated_sqlite.IntegrityError as error:
            assert "followup_attachment_cleanup_required" in str(error)
        db.rollback()
    assert not lib.dc_add_chat(owner, private_owner.encode(), b"Collision", bytes(work))
    observer = lib.dc_open_chat_worker(owner, b"other")
    assert observer
    try:
        for op, fields in (("attachments.pending", {}),
                           ("attachments.read", {"draftID": single["id"]}),
                           ("attachments.remove", {"expectedID": single["id"]})):
            refusal = sdk.request(observer, op, chat=private_owner, **fields)
            assert refusal["error"] == "attachment_chat_missing", refusal
        assert not sdk.request(observer, "attachments.readQueued", chat="other", id=single["id"])["ok"]
        assert not sdk.request(observer, "attachments.remove", chat="other", expectedID=single["id"])["ok"]
    finally:
        lib.dc_close(observer)
    # This owner was opened before the worker created attachment tables. Use
    # the same owner and delete before any attachment call on an existing chat.
    assert lib.dc_delete_chat(owner, cleanup_chat)
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        assert db.execute("SELECT 1 FROM chat_followups WHERE chat=?", (cleanup_chat.decode(),)).fetchone() is None
        assert db.execute("SELECT 1 FROM chat_attachment_queue WHERE chat=?", (scope,)).fetchone() is None
        assert db.execute("SELECT 1 FROM attachment_drafts WHERE id=?", (single["id"],)).fetchone() is None
        assert db.execute("SELECT 1 FROM attachment_resources WHERE sha=?", (single["sha256"],)).fetchone() is None
    assert lib.dc_bind_identity(owner, b"fixture-owner")
    archive = wire(dict(title="Owned transcript", messages=[]))
    assert not lib.dc_transcript_restore(owner, private_owner.encode(), b"fixture-owner", archive)
    assert lib.dc_transcript_restore(owner, b"ordinary-restored", b"fixture-owner", archive)

    edit_chat = "editable-queue"
    assert lib.dc_add_chat(owner, edit_chat.encode(), b"Editable queue", bytes(work))
    original = dict(id=str(uuid4()), text="Original pending text.")
    later = dict(id=str(uuid4()), text="Long pending body. " * 40)
    assert request("chat.followups.enqueue", chat=edit_chat, **original)["ok"]
    queued = request("chat.followups.enqueue", chat=edit_chat, **later)["data"]
    item = queued["items"][1]
    assert item["text"] == later["text"] and len(item["preview"]) == 256
    assert item["version"] == sha256(later["text"].encode()).hexdigest()
    edit = dict(id=item["id"], receipt=item["receipt"], version=item["version"], text="Edited tail.")
    edited = request("chat.followups.edit", chat=edit_chat, **edit)
    assert edited["ok"], edited
    assert edited["data"]["head"] == original
    assert [row["id"] for row in edited["data"]["items"]] == [original["id"], later["id"]]
    assert edited["data"]["items"][1]["receipt"] == item["receipt"]
    assert edited["data"]["items"][1]["text"] == edit["text"]
    assert request("chat.followups.edit", chat=edit_chat, **edit)["ok"]
    assert request("chat.followups.edit", chat=edit_chat, **dict(edit, text="Stale replacement"))["error"] == "followup_changed"
    retried = request("chat.followups.enqueue", chat=edit_chat, **later)
    assert retried["ok"] and retried["data"]["items"][1]["text"] == edit["text"]
    assert request("chat.followups.edit", chat="other", **edit)["error"] == "followup_changed"
    assert request("chat.followups.withdraw", chat=edit_chat, id=item["id"], receipt=item["receipt"])["ok"]
    assert request("chat.followups.edit", chat=edit_chat, **edit)["error"] == "followup_changed"
    queued_file = work / "editable-attachment.txt"
    queued_file.write_text("Keep the exact attachment while editing.")
    sdk.get(owner, "attachments.queueFile", chat=edit_chat, path=str(queued_file), format="text")
    selected = sdk.get(owner, "attachments.pendingList", chat=edit_chat)
    attached_edit = dict(id=str(uuid4()), text="Original attachment caption.",
                        attachmentRevision=selected["revision"],
                        attachmentIDs=[entry["id"] for entry in selected["items"]])
    attached_row = request("chat.followups.enqueue", chat=edit_chat, **attached_edit)["data"]["items"][-1]
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        query = "SELECT seq,steer_run,attachment_revision,attachment_count,submission_digest FROM chat_followups WHERE chat=? AND id=?"
        before = db.execute(query, (edit_chat, attached_edit["id"])).fetchone()
        caption = dict(id=attached_row["id"], receipt=attached_row["receipt"], version=attached_row["version"],
                       text="Edited attachment caption.")
        assert request("chat.followups.edit", chat=edit_chat, **caption)["ok"]
        assert db.execute(query, (edit_chat, attached_edit["id"])).fetchone() == before
        assert before[3] == 1
    assert request("chat.followups.withdraw", chat=edit_chat, id=attached_row["id"], receipt=attached_row["receipt"])["ok"]
    legacy = dict(id=str(uuid4()), text="Original migrated pending row.", steerRun="a" * 64)
    legacy_row = request("chat.followups.enqueue", chat=edit_chat, **legacy)["data"]["items"][-1]
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        db.execute("UPDATE chat_followups SET submission_digest=NULL WHERE chat=? AND id=?", (edit_chat, legacy["id"]))
        db.commit()
    legacy_edit = dict(id=legacy_row["id"], receipt=legacy_row["receipt"],
                       version=legacy_row["version"], text="Edited migrated row.")
    assert request("chat.followups.edit", chat=edit_chat, **legacy_edit)["ok"]
    retry = request("chat.followups.enqueue", chat=edit_chat, **legacy)
    assert retry["ok"] and retry["data"]["items"][-1]["text"] == legacy_edit["text"]
    with isolated_sqlite.connect(state / "conversations.sqlite") as db:
        assert db.execute("SELECT steer_run FROM chat_followups WHERE chat=? AND id=?", (edit_chat, legacy["id"])).fetchone() == (legacy["steerRun"],)
    print("PASS pending edit preserves FIFO/receipt and original enqueue retries, rejects stale, wrong-chat and withdrawn rows")
    print("PASS editing preserves actual frozen attachment selection and submission identity")
    print("PASS migrated unsigned queue row retains original enqueue retry identity and steering run")
    if "--queue-edit-only" in sys.argv[2:]:
        lib.dc_close(owner)
        sys.exit(0)
    http.start()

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
    # 该拒绝场景明确请求旧文件工具。默认的工作区只暴露 Shell，其余队列场景沿用默认配置。
    review_settings = wire(dict(json.loads(settings), desktop_file_profile="dsh-rc3")) if sys.platform == "darwin" else settings
    control = lib.dc_live_permissions_open()
    assert active_worker and control
    outcomes = []
    turn = Thread(target=lambda: outcomes.append(take(lib.dc_run_message_with_live_permissions(
        active_worker, b"chat", review_settings, b"Review this write.", C.byref(hooks), b"", None,
        None, None, None, None, control))))
    try:
        turn.start()
        assert entered.wait(8) and source_runs, (outcomes, entered.is_set(), source_runs)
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
            rows = db.execute("SELECT id,canonical_seq,digest,body FROM chat_followups WHERE chat='chat' ORDER BY seq").fetchall()
            history = json.loads(db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])["messages"]
            assert len(rows) == 2, rows
            for (ident, seq, digest, body), expected in zip(rows, (first, second)):
                assert ident == expected["id"] and body is None
                assert digest == sha256(expected["text"].encode()).hexdigest()
                assert history[seq]["_dunlin_message_id"] == ident and history[seq]["content"] == expected["text"]
        print("PASS FIFO, exact scope, attachments retained, unknown blocked, atomic rollback, stale writer and no replay")
        for name in ("withdraw", "attached"):
            assert lib.dc_add_chat(owner, name.encode(), name.encode(), bytes(work))
            sdk.get(owner, "chats.update", id=name, field="model", value="fixture")
        cancelled = dict(id="aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa", text="Withdraw this.")
        waiting = dict(id="bbbbbbbb-bbbb-4bbb-bbbb-bbbbbbbbbbbb", text="Keep this.")
        assert request("chat.followups.enqueue", chat="withdraw", **cancelled)["ok"]
        assert request("chat.followups.enqueue", chat="withdraw", **waiting)["ok"]
        receipt = pending("withdraw")["items"][0]["receipt"]
        assert not request("chat.followups.withdraw", chat="withdraw", id=cancelled["id"], receipt="0")["ok"]
        for _ in range(2):
            withdrawn = request("chat.followups.withdraw", chat="withdraw", id=cancelled["id"], receipt=receipt)
            assert withdrawn["ok"] and withdrawn["data"]["head"] == waiting
        assert request("chat.followups.enqueue", chat="withdraw", **cancelled)["data"]["count"] == 1
        changed = request("chat.followups.enqueue", chat="withdraw", steerRun="a" * 64, **cancelled)
        assert changed["error"] == "followup_submission_conflict"
        with isolated_sqlite.connect(state / "conversations.sqlite") as db:
            assert db.execute("SELECT id FROM chat_followups WHERE chat='withdraw' AND canonical_seq IS NULL "
                              "ORDER BY seq LIMIT 1").fetchone() == (waiting["id"],)
        assert send(waiting, chat=b"withdraw") == ("completed", 1)
        frozen_file = work / "owned-frozen.txt"
        frozen_file.write_text("First queued attachment.")
        sdk.get(owner, "attachments.queueFile", chat="attached", path=str(frozen_file), format="text")
        frozen = sdk.get(owner, "attachments.pendingList", chat="attached")
        attached = dict(id="cccccccc-cccc-4ccc-accc-cccccccccccc", text="",
                        attachmentRevision=frozen["revision"],
                        attachmentIDs=[item["id"] for item in frozen["items"]])
        assert request("chat.followups.enqueue", chat="attached", **attached)["ok"]
        assert not sdk.get(owner, "attachments.pendingList", chat="attached")["items"]
        later_file = work / "owned-later.txt"
        later_file.write_text("Later composer attachment.")
        sdk.get(owner, "attachments.queueFile", chat="attached", path=str(later_file), format="text")
        later = sdk.get(owner, "attachments.pendingList", chat="attached")
        assert request("chat.followups.enqueue", chat="attached", **attached)["data"]["count"] == 1
        changed = dict(attached, attachmentRevision=later["revision"],
                       attachmentIDs=[item["id"] for item in later["items"]])
        assert request("chat.followups.enqueue", chat="attached", **changed)["error"] == "followup_submission_conflict"
        assert pending("attached")["items"][0]["attachmentCount"] == 1
        assert send(pending("attached")["head"], chat=b"attached") == ("completed", 1)
        assert sdk.get(owner, "attachments.pendingList", chat="attached") == later
        with isolated_sqlite.connect(state / "conversations.sqlite") as db:
            attachment = db.execute("SELECT id FROM attachment_messages WHERE scope=1 AND owner='attached'").fetchall()
            assert attachment == [(frozen["items"][0]["id"],)]
        assert request("chat.followups.enqueue", chat="attached", **attached)["data"]["count"] == 0
        if sys.platform == "darwin":
            # 在首条排队消息提交后才投递协作消息，确保两次输入有独立的来源和认领事务。
            mail = root / "mail"
            mail.mkdir()
            private = "PINNED_BUT_NOT_SELECTED_825"
            (mail / "unused.txt").write_text(private)
            sdk.get(owner, "projects.create", id="mail", name="Mail", path=str(mail),
                    instructions="", model="", policy="ask", context=["unused.txt"])
            for name in ("sender", "manual-inbox", "auto-inbox"):
                assert lib.dc_add_chat(owner, name.encode(), name.encode(), bytes(mail))
                sdk.get(owner, "chats.update", id=name, field="model", value="fixture")
                sdk.get(owner, "chats.update", id=name, field="project", value="mail")
                sdk.get(owner, "agents.join", project="mail", chat=name)
            for name, auto in (("manual-inbox", False), ("auto-inbox", True)):
                mail_id = "late-" + name
                late = "LATE_MAIL_" + name
                sent = []

                @EVENT
                def after_source(_user, event_name, body):
                    if event_name == b"chat.commit" and not sent:
                        sent.append(sdk.request(owner, "agents.send", project="mail", sender="sender",
                                                receiver=name, id=mail_id, target="next-turn", text=late))

                queued = dict(id=str(uuid4()), text="Deliver queued text once.")
                assert request("chat.followups.enqueue", chat=name, **queued)["ok"]
                config = dict(json.loads(settings), desktop_project_context=[])
                if auto:
                    config["desktop_inbox_profile"] = "dsh-rc3"
                before = len(server.requests)
                result = send(queued, Hooks(None, after_source, APPROVE(), CANCEL()), name.encode(), wire(config))
                assert len(sent) == 1 and sent[0]["ok"], sent
                assert result == ("completed", 1), result
                turns = server.requests[before:]
                assert len(turns) == 1 + int(auto) and pending(name)["count"] == 0
                assert late not in json.dumps(turns[0]) and private not in json.dumps(turns)
                if auto:
                    assert late in turns[1]["messages"][-1]["content"]
                with isolated_sqlite.connect(state / "conversations.sqlite") as db:
                    first, = db.execute("SELECT canonical_seq FROM chat_followups WHERE chat=? AND id=?",
                                        (name, queued["id"])).fetchone()
                    second, = db.execute("SELECT ack_sequence FROM agent_mailbox_messages WHERE message_id=?",
                                         (mail_id,)).fetchone()
                    assert first is not None and (second > first if auto else second is None)
                assert send(queued, chat=name.encode()) == ("busy", 0)
                assert len(server.requests) == before + 1 + int(auto)
            print("PASS queued chat and late mail have independent acknowledgments, no implicit files or replay")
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
                retained = pending(name)
                assert retained["count"] == 1 and retained["head"] == queued
                assert retained["items"][0]["id"] == queued["id"]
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
