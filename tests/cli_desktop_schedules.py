"""用隔离桌面身份、真实日程服务和回环模型检验提醒。参数为 CLI SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
from datetime import datetime, timezone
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

from cli_desktop_controls import cli, library, running_owner
from cli_desktop_schedule_owner import Model
from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal_tools import Peer
from desktop_plan_review import ModelServer
from desktop_schedule_delivery import tick
from desktop_skill_draft_management import SDK, wire

sdk = SDK(library)
sdk.lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
sdk.lib.dc_read_view.restype = C.c_void_p
PROMPT = "  PRIVATE_BODY 核对🍃\r\n第二行\nyes\n"
TITLE = "PRIVATE_TITLE 会议"
SUMMARY = {"id", "kind", "state", "targetMs", "revision"}


@contextmanager
def store(root):
    catalog = sdk.lib.dc_identity_open(os.fsencode(root))
    db = sdk.lib.dc_open(os.fsencode(root))
    assert catalog and db
    try:
        yield db
    finally:
        sdk.lib.dc_close(db)
        sdk.lib.dc_identity_close(catalog)


def setup(root, chats, endpoint=None):
    root.mkdir(mode=0o700)
    work = root.parent / (root.name + "-work")
    work.mkdir(mode=0o700)
    with store(root) as db:
        if endpoint:
            profile = dict(id="owner-profile", name="Fixture", model="owned-schedule-model",
                           authentication="none", endpoint=endpoint, protocolName="chat", maxOutput=256)
            sdk.get(db, "config.save", revision=0, providers=[], models=[profile])
        for chat in chats:
            assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
            if endpoint:
                sdk.get(db, "chats.update", id=chat, field="model", value=profile["id"])
    return work


def command(root, *args, identity="local"):
    who = [] if identity is None else ["--identity", identity]
    return [cli, "--desktop-data", str(root), "--json", *who, *map(str, args)]


def run(root, *args, body=b"", code=0, identity="local"):
    p = subprocess.run(command(root, *args, identity=identity), input=body, cwd=root.parent,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=15)
    assert p.returncode == code, (args, p.returncode, p.stdout[:200], p.stderr[:200])
    assert b"PRIVATE_DRAFT" not in p.stdout + p.stderr and b"credentialID" not in p.stdout + p.stderr
    assert b"127.0.0.1" not in p.stdout + p.stderr
    if code or "schedule-detail" not in args:
        assert b"PRIVATE_BODY" not in p.stdout + p.stderr and b"PRIVATE_TITLE" not in p.stdout + p.stderr
    assert not p.stderr and len(p.stdout.splitlines()) == 1, (args, p.stderr[:200])
    row = json.loads(p.stdout)
    if code:
        assert row["status"] == "error"
    else:
        assert row["identity"] == identity
    return row


def create(root, chat, *rule, title=TITLE, prompt=PROMPT):
    result = run(root, "--stdin", "schedule-create", chat, title, *rule, body=prompt.encode())
    row = result["schedule"]
    assert set(result) == {"identity", "chat", "schedule"} and result["chat"] == chat
    assert set(row) == SUMMARY and row["kind"] == rule[0]
    assert row["state"] == "active" and row["revision"] == 1 and row["id"].startswith("schedule-")
    return row


def change(cmd, chat, row, *tail):
    return ["--revision", row["revision"], "schedule-" + cmd, chat, row["id"], row["targetMs"], *tail]


def detail(root, chat, row):
    result = run(root, "schedule-detail", chat, row["id"])
    assert result["chat"] == chat and set(result) == {"identity", "chat", "schedule"}
    assert set(result["schedule"]) == {"id", "state", "revision", "targetMs", "timing", "title", "prompt"}
    return result["schedule"]


def confirm(root, action, chat, row, answer, code, between=None):
    # 只回应临时身份的提醒管理提示。模型工具没有审批回调，不能把其请求当作管理确认。
    master, slave = pty.openpty()
    try:
        cmd = command(root, *change(action, chat, row))
        with subprocess.Popen(cmd, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as proc:
            try:
                if answer is None:
                    ready = select.select([master, proc.stdout], [], [], 10)[0]
                    assert proc.stdout in ready and master not in ready, "invalid reminder prompted for activation"
                else:
                    shown = b""
                    while b"[y/N]" not in shown:
                        assert select.select([master], [], [], 10)[0], (shown, proc.poll())
                        shown += os.read(master, 4096)
                    expected = b"Enable this reminder?" if action == "enable" else b"Cancel all future deliveries"
                    assert expected in shown and shown.startswith(b"Identity local, chat " + chat.encode() + b",")
                    assert row["id"].encode() in shown and str(row["targetMs"]).encode() in shown
                    assert b"PRIVATE_" not in shown
                    if between:
                        between()
                    os.write(master, answer.encode() + b"\n")
                out, _ = proc.communicate(timeout=15)
                assert proc.returncode == code and len(out.splitlines()) == 1, (proc.returncode, out[:200])
                assert b"PRIVATE_" not in out
                result = json.loads(out)
                if code:
                    assert result["status"] == "error"
                    return None
                assert result["chat"] == chat and result["identity"] == "local"
                assert set(result["schedule"]) == SUMMARY
                return result["schedule"]
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)


def validation(root):
    setup(root, ["chat", "other", "archived"])
    good = ("--stdin", "schedule-create", "chat", TITLE, "every", 60)
    with store(root) as db:
        sdk.get(db, "chats.update", id="archived", field="archived", value=True)
        sdk.get(db, "chats.update", id="chat", field="draft", value="PRIVATE_DRAFT")
        assert not run(root, "schedule-history", "chat")["receipts"]
        run(root, *good, code=69, body=PROMPT.encode())
        for op in ("schedule.pause", "schedule.enable", "schedule.update", "schedule.delete", "schedule.create"):
            denied = sdk.take(sdk.lib.dc_read_view(os.fsencode(root), wire(dict(op=op, chat="chat"))))
            assert denied == {"ok": False, "error": "unsupported_read_view"}
    run(root, *good, identity=None, code=64)
    run(root, *good, identity="other", code=69)
    run(root, "--permissions", "agent", *good, code=64)
    run(root, "--approval-default", "yes", *good, code=64)
    run(root, "--stdin", "schedule-create", "archived", TITLE, "after", 10, body=b"test", code=1)
    run(root, "schedule-history", "archived", code=1)
    for args in [good[1:], ("--revision", 0, *good), ("schedule-fake", "chat"),
                 ("schedule-detail", "chat", "../bad"), ("--stdin", "schedule-due", "chat"),
                 ("--revision", 1, "schedule-history", "chat"), ("schedule-history", "chat", "bad", 0, 1),
                 ("schedule-paused", "chat", 1, "bad/"), ("schedule-edit", "chat", "id", 1, TITLE),
                 ("--revision", 0, "schedule-pause", "chat", "id", 1),
                 ("--revision", 1, "--stdin", "schedule-enable", "chat", "id", 1),
                 ("--revision", 2**63-1, "schedule-pause", "chat", "id", 1),
                 ("--revision", 1, "schedule-edit", "chat", "id", 0, TITLE),
                 ("--stdin", "schedule-create", "chat", "x"*481, "after", 1),
                 ("--stdin", "schedule-create", "chat", "bad\nlabel", "after", 1)]:
        run(root, *args, body=PROMPT.encode(), code=64)
    for invalid in (b"", b"  \n", b"x\0y", b"\xff", b"x"*16385):
        run(root, *good, body=invalid, code=64)
    for rule in [("after", 0), ("after", 2**63), ("every", 59), ("every", "+60"), ("at", 1),
                 ("at", "2035-02-29", "09:00", "UTC"), ("daily", "24:00", "UTC"),
                 ("daily", "14:00", "../UTC"), ("daily", "14:00", "Invalid/Zone"),
                 ("weekly", 0, "12:00", "UTC"), ("weekly", 128, "12:00", "UTC"),
                 ("cron", "0 0 * *", "UTC"), ("cron", "0 */0 * * *", "UTC"),
                 ("at", 9999999999999, "UTC"), ("every", 60, "extra"), ("raw", '{"op":"schedule.delete"}')]:
        run(root, *good[:4], *rule, code=64, body=PROMPT.encode())
    assert not run(root, "schedules", "chat")["schedules"]
    with store(root) as db:
        assert not sdk.get(db, "schedule.list", chat="chat")
        assert sdk.get(db, "chats.metadata", id="chat")["draft"] == "PRIVATE_DRAFT"
    print("PASS strict identity, read-only operations, writer conflict, invalid UTF-8/length, rule and option rejection")


def lifecycle(root):
    chat = "chat"
    row = create(root, chat, "every", 60)
    original = detail(root, chat, row)
    assert original == dict(id=row["id"], revision=1, state="active", targetMs=row["targetMs"],
                            timing=dict(kind="every", seconds=60), prompt=PROMPT, title=TITLE)
    assert run(root, "schedules", chat)["schedules"] == [row]
    run(root, "schedule-detail", "other", row["id"], code=1)
    run(root, *change("pause", "other", row), code=1)
    with store(root) as db:
        assert sdk.get(db, "schedule.get", chat=chat, id=row["id"]) == dict(original, chat=chat)
        assert detail(root, chat, row) == original
        run(root, *change("pause", chat, row), code=69)
        run(root, *change("edit", chat, row, "changed"), code=69)
        assert sdk.get(db, "chats.metadata", id=chat)["draft"] == "PRIVATE_DRAFT"
        assert not sdk.take(sdk.lib.dc_messages(db, chat.encode()))
    run(root, *change("pause", chat, dict(row, targetMs=row["targetMs"]+1)), code=69)
    assert run(root, "--stdin", *change("edit", chat, row, TITLE), body=PROMPT.encode())["schedule"] == row
    paused = run(root, *change("pause", chat, row))["schedule"]
    assert paused == dict(row, revision=2, state="paused")
    assert not run(root, "schedules", chat)["schedules"]
    assert run(root, "schedule-paused", chat)["schedules"] == [paused]
    run(root, *change("pause", chat, paused), code=1)
    run(root, *change("edit", chat, row, "stale"), code=69)
    for cmd in ("enable", "cancel", "delete"):
        run(root, *change(cmd, chat, paused), code=64, body=b"yes\n")
    confirm(root, "enable", chat, paused, "n", 1)
    edited = run(root, "--stdin", *change("edit", chat, paused, TITLE+"2"), body=b"x"*16384)["schedule"]
    assert edited == dict(paused, revision=3) and detail(root, chat, edited)["prompt"] == "x"*16384
    active = confirm(root, "enable", chat, edited, "yes", 0)
    assert active == dict(row, revision=4)
    confirm(root, "cancel", chat, active, "no", 1)
    assert detail(root, chat, active)["revision"] == 4

    def concurrent_edit():
        with store(root) as db:
            other = sdk.get(db, "schedule.update", chat=chat, id=active["id"], revision=4,
                            targetMs=active["targetMs"], title="Concurrent")
            assert other["revision"] == 5 and other["targetMs"] == row["targetMs"]

    confirm(root, "delete", chat, active, "yes", 69, between=concurrent_edit)
    latest = detail(root, chat, active)
    assert latest["title"] == "Concurrent" and latest["state"] == "active"
    cancelled = confirm(root, "cancel", chat, latest, "y", 0)
    assert cancelled == dict(row, revision=6, state="cancelled")
    assert detail(root, chat, cancelled)["state"] == "cancelled"
    run(root, *change("edit", chat, cancelled, TITLE), code=1)
    assert not run(root, "schedules", chat)["schedules"] and not run(root, "schedule-history", chat)["receipts"]
    print("PASS GUI-compatible readback, no-op and paused edits, stable target, two leases, explicit consent, stale and cancelled guards")


def identity_race(root):
    r, w = os.pipe()
    try:
        # 保留写端直至两次身份切换结束，确认读完管道之前没有取得任何写租约。
        n = os.write(w, PROMPT.encode())
        assert n == len(PROMPT.encode())
        cmd = command(root, "--stdin", "schedule-create", "chat", TITLE, "after", 1)
        with subprocess.Popen(cmd, cwd=root.parent, stdin=r, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                limit = time.monotonic() + 10
                while select.select([r], [], [], 0)[0]:
                    assert proc.poll() is None and time.monotonic() < limit
                    time.sleep(.01)
                assert proc.poll() is None
                with store(root) as db:
                    assert not sdk.get(db, "schedule.list", chat="chat")
                catalog = sdk.lib.dc_identity_open(os.fsencode(root))
                assert catalog

                def request(**args):
                    result = sdk.take(sdk.lib.dc_identity_request(catalog, wire(args)))
                    assert result["ok"]
                    return result["data"]

                try:
                    rows = request(op="create", id="second", name="Second", kind="person", members=[])
                    other = next(row for row in rows if row["id"] == "second")
                    alt = sdk.lib.dc_open(os.fsencode(other["directory"]))
                    assert alt
                    try:
                        assert sdk.lib.dc_add_chat(alt, b"chat", b"chat", b"")
                    finally:
                        sdk.lib.dc_close(alt)
                    selected = request(op="select", id="second", epoch=other["epoch"])
                    run(root, "schedule-history", "chat", code=69)
                    assert not run(root, "schedules", "chat", identity="second")["schedules"]
                    request(op="select", id="local", epoch=next(x["epoch"] for x in selected if x["id"] == "local"))
                finally:
                    sdk.lib.dc_identity_close(catalog)
                os.close(w)
                w = None
                out, err = proc.communicate(timeout=10)
                assert proc.returncode == 69 and not err and json.loads(out)["status"] == "error"
                assert b"PRIVATE_" not in out
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(r)
        if w is not None:
            os.close(w)
    assert not run(root, "schedules", "chat")["schedules"]
    print("PASS stdin waits without leases, identity switch away and back invalidates the original request")


def calendar(root):
    chat = "chat"
    exact = int(time.time())*1000 + 86400000
    at = create(root, chat, "at", exact)
    assert at["targetMs"] == exact and detail(root, chat, at)["timing"] == dict(kind="at", utcMs=exact)
    spring = ("at", "2035-03-11", "02:30", "America/New_York")
    run(root, "--stdin", "schedule-create", chat, TITLE, *spring, body=PROMPT.encode(), code=64)
    fall = ("at", "2035-11-04", "01:30:00.125", "us/eastern")
    local = create(root, chat, *fall)
    assert local["targetMs"] == int(datetime(2035, 11, 4, 5, 30, tzinfo=timezone.utc).timestamp())*1000 + 125
    assert detail(root, chat, local)["timing"] == dict(kind="at", date=fall[1], time=fall[2],
                                                      timeZone="America/New_York")
    daily = create(root, chat, "daily", "09:12", "Asia/Shanghai")
    wall = datetime.fromtimestamp(daily["targetMs"]/1000, tz=timezone.utc)
    assert (wall.hour, wall.minute, wall.second) == (1, 12, 0)
    weekly = create(root, chat, "weekly", 65, "03:15:06", "ETC/UTC")
    when = datetime.fromtimestamp(weekly["targetMs"]/1000, tz=timezone.utc)
    assert when.weekday() in (0, 6) and when.strftime("%H:%M:%S") == "03:15:06"
    assert detail(root, chat, weekly)["timing"] == dict(kind="weekly", weekdayMask=65, time="03:15:06", timeZone="UTC")
    same = run(root, *change("edit", chat, weekly, TITLE, "weekly", 65, "03:15:06", "Etc/UTC"))
    assert same["schedule"] == weekly
    cron = run(root, "--stdin", *change("edit", chat, weekly, TITLE, "cron", "15 8 * * 1-5", "UTC"),
               body=PROMPT.encode())["schedule"]
    due = datetime.fromtimestamp(cron["targetMs"]/1000, tz=timezone.utc)
    assert cron["kind"] == "cron" and cron["revision"] == 2
    assert due.weekday() < 5 and due.strftime("%H:%M:%S") == "08:15:00"
    assert detail(root, chat, cron)["timing"]["expression"] == "15 8 * * 1-5"
    run(root, *change("edit", chat, cron, "invalid", "daily", "11:75", "UTC"), code=64)
    assert detail(root, chat, cron)["revision"] == 2
    for current in (daily, cron, local):
        paused = run(root, *change("pause", chat, current))["schedule"]
        assert confirm(root, "enable", chat, paused, "yes", 0) == dict(current, revision=current["revision"]+2)
    assert not run(root, "schedule-due", chat)["schedules"]
    print("PASS UTC ms, Shanghai clock, DST missing/ambiguous time, alias no-op, weekly mask, retiming and cron")


def integrity(root):
    chat = "other"
    row = create(root, chat, "after", 3600)
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        with db:
            db.execute("CREATE TRIGGER refuse_pause BEFORE UPDATE OF state ON session_schedules "
                       "WHEN NEW.state=4 BEGIN SELECT RAISE(ABORT,'PRIVATE_BODY'); END")
        run(root, *change("pause", chat, row), code=1)
        assert detail(root, chat, row)["revision"] == 1
        with db:
            db.execute("DROP TRIGGER refuse_pause")
            db.execute("UPDATE session_schedules SET rule=? WHERE id=?",
                       (json.dumps(dict(kind="after", seconds=3600, credentialID="PRIVATE_BODY")), row["id"]))
        run(root, "schedule-detail", chat, row["id"], code=1)
        assert run(root, "schedules", chat)["schedules"] == [row]
        with db:
            db.execute("UPDATE session_schedules SET rule=? WHERE id=?",
                       (json.dumps(dict(kind="after", seconds=3600)), row["id"]))
            db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,started) "
                       "VALUES(50,'other','owned','test','PRIVATE_BODY','awaiting',123)")
        run(root, *change("pause", chat, row), code=1)
        assert db.execute("SELECT status FROM grant_records WHERE id=50").fetchall() == [("awaiting",)]
        with db:
            db.execute("UPDATE grant_records SET status='denied' WHERE id=50")
    # 辅助 SQLite 最后关闭会移走 WAL 和共享索引，按桌面正常启动流程重新建立持久旁文件。
    with store(root) as db:
        current = sdk.get(db, "schedule.get", chat=chat, id=row["id"])
        assert current["state"] == "active" and current["revision"] == row["revision"]
    paused = run(root, *change("pause", chat, row))["schedule"]
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        with db:
            db.execute("UPDATE session_schedules SET rule=? WHERE id=?",
                       (json.dumps(dict(kind="every", seconds=1)), row["id"]))
        confirm(root, "enable", chat, paused, None, 1)
        with store(root) as owner:
            response = sdk.request(owner, "schedule.enable", chat=chat, id=row["id"],
                                   revision=paused["revision"], targetMs=paused["targetMs"])
            assert response == {"ok": False, "error": "schedule_invalid_timing"}, response
        assert db.execute("SELECT state,revision FROM session_schedules WHERE id=?", (row["id"],)).fetchall() == [(4, 2)]
        with db:
            db.execute("UPDATE session_schedules SET rule=? WHERE id=?",
                       (json.dumps(dict(kind="after", seconds=3600)), row["id"]))
    with store(root) as db:
        assert sdk.get(db, "schedule.get", chat=chat, id=row["id"])["state"] == "paused"
    assert confirm(root, "delete", chat, paused, "yes", 0) == dict(row, state="cancelled", revision=3)
    print("PASS storage rollback, untrusted detail and reactivation blocked, pending grant untouched, paused deletion confirmed")


def page_limits(root):
    setup(root, ["due", "paused"])
    future = int(time.time())*1000 + 86400000
    with store(root) as db:
        def add(chat, timing):
            return sdk.get(db, "schedule.create", chat=chat, title=TITLE, prompt=PROMPT, timing=timing)

        batch = [add("due", dict(kind="after", seconds=1)) for _ in range(64)]
        add("due", dict(kind="at", utcMs=future))
        paused = []
        for _ in range(65):
            row = add("paused", dict(kind="at", utcMs=future))
            saved = sdk.get(db, "schedule.pause", chat="paused", id=row["id"], revision=1, targetMs=future)
            assert saved["revision"] == 2 and saved["state"] == "paused"
            paused.append(saved["id"])
        first = run(root, "schedule-paused", "paused")
        assert first["has_more"] and len(first["schedules"]) == 64
        assert first["next"] == dict(targetMs=future, id=sorted(paused)[63])
        last = run(root, "schedule-paused", "paused", future, first["next"]["id"])
        assert not last["has_more"] and len(last["schedules"]) == 1
        assert [x["id"] for x in first["schedules"] + last["schedules"]] == sorted(paused)
        assert not run(root, "schedules", "paused")["schedules"]
        assert not run(root, "schedule-due", "paused")["schedules"]
        time.sleep(max(0, max(x["targetMs"] for x in batch)/1000-time.time()+.01))
        due = run(root, "schedule-due", "due")
        assert len(due["schedules"]) == 64 and all(x["targetMs"] <= due["asOfMs"] for x in due["schedules"])
        assert not due["has_more"] and "next" not in due, (len(due["schedules"]), due.get("next"))
        extra = add("due", dict(kind="after", seconds=1))
        time.sleep(max(0, extra["targetMs"]/1000-time.time()+.01))
        first = run(root, "schedule-due", "due")
        assert first["has_more"] and first["schedules"] == due["schedules"]
        cursor = first["next"]
        tail = run(root, "schedule-due", "due", cursor["targetMs"], cursor["id"])
        assert not tail["has_more"] and [r["id"] for r in tail["schedules"]] == [extra["id"]]
        assert not run(root, "schedule-history", "due")["receipts"]
        assert not sdk.take(sdk.lib.dc_messages(db, b"due"))
    print("PASS 65 paused with a tied cursor, exactly 64 due plus a future row, no false next page or delivery")


@contextmanager
def model():
    with ModelServer(("127.0.0.1", 0), Model) as peer:
        peer.mode, peer.calls, peer.errors = "completed", [], []
        peer.started, peer.release = threading.Event(), threading.Event()
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            yield peer, "http://127.0.0.1:%d/v1" % peer.server_port
            assert not peer.errors, peer.errors
        finally:
            peer.release.set()
            peer.shutdown()
            worker.join()


def receipt_keys(row):
    return (row["id"], row["revision"], row["occurrenceMs"])


def compare_receipts(root, chat, rows):
    # 独立进程比对持久回执，避免另一个 SQLite 库关闭文件释放宿主的锁。
    with closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        values = db.execute("SELECT id,revision,occurrence_ms,decision_ms,source_sequence,run,state "
                            "FROM session_schedule_receipts WHERE identity='local' AND session=? "
                            "ORDER BY decision_ms DESC,id DESC,revision DESC,occurrence_ms DESC", (chat,)).fetchall()
    states = {1: "running", 2: "completed", 3: "failed", 4: "stopped", 5: "interrupted", 6: "effect_unknown"}
    assert rows == [dict(id=i, revision=r, occurrenceMs=o, decisionMs=d, sourceSequence=s,
                         run=run_id, state=states[state]) for i, r, o, d, s, run_id, state in values]


def gui_delivery(root):
    with model() as (peer, endpoint):
        chat = "recurring"
        setup(root, [chat, "other", "once"], endpoint)
        cfg = dict(base_url=endpoint, model="owned-schedule-model", protocol="chat", stream=False,
                   desktop_profile_id="owner-profile", desktop_auth="none", desktop_tools="ask")
        row = create(root, chat, "every", 60, prompt="Owned original chat")
        paused = run(root, *change("pause", chat, row))["schedule"]
        when = row["targetMs"] + 125000
        with store(root) as db:
            assert tick(sdk, db, chat, cfg, when)["error"] == "schedule_not_due"
            assert not peer.calls
            assert not sdk.take(sdk.lib.dc_messages(db, chat.encode()))
        active = confirm(root, "enable", chat, paused, "yes", 0)
        with store(root) as db:
            assert tick(sdk, db, chat, cfg, when)["status"] == "completed"
            assert tick(sdk, db, chat, cfg, when)["error"] == "schedule_not_due"
            assert len(peer.calls) == 1
            delivered = detail(root, chat, active)
            assert delivered["revision"] == active["revision"] and delivered["targetMs"] == row["targetMs"]+180000
            receipt, = run(root, "schedule-history", chat)["receipts"]
            assert receipt_keys(receipt) == (row["id"], 3, row["targetMs"]+120000)
            assert receipt["state"] == "completed" and receipt["decisionMs"] == when
            compare_receipts(root, chat, [receipt])
            assert sdk.request(db, "schedule.delete", chat=chat, id=row["id"], revision=3,
                               targetMs=row["targetMs"])["error"] == "schedule_stale"
            assert sdk.request(db, "schedule.pause", chat=chat, id=row["id"], revision=3,
                               targetMs=row["targetMs"])["error"] == "schedule_stale"
        for op, args in [("edit", [TITLE]), ("pause", [])]:
            run(root, *change(op, chat, active, *args), code=69)
        assert detail(root, chat, active) == delivered
        cancelled = confirm(root, "delete", chat, delivered, "yes", 0)
        assert cancelled["state"] == "cancelled" and run(root, "schedule-history", chat)["receipts"] == [receipt]
        print("PASS GUI host tick skips pause, coalesces missed intervals once, rejects stale same-version target, retains receipt")

        # 一次最多准入 64 条。两批使用同一个决策时间，跨页的顺序必须可重现。
        target = int(time.time())*1000 + 86400000
        with store(root) as db:
            added = [sdk.get(db, "schedule.create", chat="other", timing=dict(kind="at", utcMs=target),
                             title="batch", prompt="Owned original chat")["id"] for _ in range(65)]
            for _ in range(2):
                assert tick(sdk, db, "other", cfg, target)["status"] == "completed"
            assert len(peer.calls) == 3
            first = run(root, "schedule-history", "other")
            assert first["has_more"] and len(first["receipts"]) == 64
            assert receipt_keys(first["next"]) == receipt_keys(first["receipts"][-1])
            second = run(root, "schedule-history", "other", *receipt_keys(first["next"]))
            assert not second["has_more"] and "next" not in second and len(second["receipts"]) == 1
            history = first["receipts"] + second["receipts"]
            assert [r["id"] for r in history] == sorted(added, reverse=True)
            assert len({r["run"] for r in history}) == 2 and all(r["state"] == "completed" for r in history)
            compare_receipts(root, "other", history)
            run(root, "schedule-history", chat, *receipt_keys(first["next"]), code=1)
            assert not run(root, "schedule-history", "other", *receipt_keys(history[-1]))["receipts"]
            assert not run(root, "schedule-due", "other")["schedules"]
        print("PASS 65 actual committed receipts across two same-clock batches, no duplicates and no cross-chat cursor")
        # 一次性提醒在准入后不推进时间、也不增加版本。旧确认不能篡改已经耗尽的记录。
        once = create(root, "once", "after", 1, prompt="Owned original chat")

        def delivered_during_review():
            with store(root) as db:
                assert tick(sdk, db, "once", cfg, once["targetMs"])["status"] == "completed"

        confirm(root, "cancel", "once", once, "yes", 69, between=delivered_during_review)
        assert detail(root, "once", once)["state"] == "exhausted"
        confirm(root, "delete", "once", once, None, 1)
        finished, = run(root, "schedule-history", "once")["receipts"]
        assert finished["state"] == "completed" and finished["id"] == once["id"]
        print("PASS stale cancellation refused after an intervening one-shot delivery with unchanged revision and target")


def owner_delivery(root):
    with model() as (peer, endpoint):
        work = setup(root, ["denied", "original", "draft"], endpoint)
        with store(root) as db:
            sdk.get(db, "permissions.set", chat="denied", mode="full-access")
            sdk.get(db, "chats.update", id="draft", field="draft", value="PRIVATE_DRAFT")
        draft = create(root, "draft", "after", 1, title="draft", prompt="Owned original chat")
        denied, original, held = [
            create(root, chat, "after", 1, title=title, prompt="Owned original chat")
            for chat, title in [("denied", "denied"), ("original", "one"), ("original", "paused")]]
        paused = run(root, *change("pause", "original", held))["schedule"]
        time.sleep(max(0, held["targetMs"]/1000-time.time()+.01))
        assert run(root, "schedule-due", "original")["schedules"] == [original]
        assert not run(root, "schedule-history", "original")["receipts"]
        peer.mode = "wait"

        def wait_for(owner, check):
            deadline = time.monotonic() + 15
            while not check():
                assert owner.poll() is None and not peer.errors, (owner.poll(), peer.errors)
                assert time.monotonic() < deadline, peer.calls
                time.sleep(.04)

        with running_owner(root.parent, root) as owner:
            wait_for(owner, peer.started.is_set)
            try:
                busy, = run(root, "schedule-history", "denied")["receipts"]
                assert busy["state"] == "running" and busy["id"] == denied["id"]
                assert detail(root, "denied", denied)["state"] == "exhausted"
                run(root, "--stdin", "schedule-create", "original", "busy", "after", 1, body=b"blocked", code=69)
            finally:
                peer.release.set()
            wait_for(owner, lambda: any(r["state"] == "completed" for r in run(
                root, "schedule-history", "original")["receipts"]))
            refused, = run(root, "schedule-history", "denied")["receipts"]
            success, = run(root, "schedule-history", "original")["receipts"]
            assert refused == dict(busy, state="failed") and success["id"] == original["id"]
            assert success["occurrenceMs"] == original["targetMs"] and success["sourceSequence"] == 0
            assert not run(root, "schedule-due", "original")["schedules"]
            assert run(root, "schedule-paused", "original")["schedules"] == [paused]
            assert peer.calls == [("denied", "user"), ("original", "user")]
            compare_receipts(root, "denied", [refused])
            compare_receipts(root, "original", [success])
        assert owner.returncode == 0 and not (work/"scheduled-write.txt").exists()
        with store(root) as db:
            messages = sdk.take(sdk.lib.dc_messages(db, b"original"))
            event, = [m for m in messages if (m.get("source") or {}).get("kind") == "schedule"]
            assert event["sequence"] == success["sourceSequence"]
            assert event["source"]["occurrences"] == [dict(id=original["id"], revision=1,
                                                           scheduledAtMs=original["targetMs"])]
            assert "OWNED_SCHEDULE_RESULT" in messages[-1]["content"]
        enabled = confirm(root, "enable", "original", paused, "yes", 0)
        assert run(root, "schedule-due", "original")["schedules"] == [enabled]
        with running_owner(root.parent, root) as owner:
            wait_for(owner, lambda: any(r["state"] == "completed" and r["id"] == enabled["id"]
                                        for r in run(root, "schedule-history", "original")["receipts"]))
            time.sleep(1.1)
            final, older = run(root, "schedule-history", "original")["receipts"]
            assert older == success and receipt_keys(final) == (held["id"], 3, held["targetMs"])
            assert peer.calls == [("denied", "user"), ("original", "user"), ("original", "user")]
            assert run(root, "schedule-history", "denied")["receipts"] == [refused]
            assert not run(root, "schedule-history", "draft")["receipts"]
            assert run(root, "schedule-due", "draft")["schedules"] == [draft]
        assert owner.returncode == 0 and not (work/"scheduled-write.txt").exists()
        print("PASS real owner handoff, running vs exhausted, denied write under full access, original source, overdue resume, restart without replay")


def protected_pause(root):
    with ModelServer(("127.0.0.1", 0), Peer) as peer:
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            url = "http://127.0.0.1:%d/v1" % peer.server_port
            setup(root, ["chat"], url)
            row = create(root, "chat", "every", 60)
            paused = run(root, *change("pause", "chat", row))["schedule"]
            cfg = wire(dict(base_url=url, model="owned-schedule-model", protocol="chat",
                            stream=False, desktop_tools="ask"))
            with store(root) as db:
                for op, args in [("list", {}), ("update", dict(id=row["id"], title="change")),
                                 ("delete", dict(id=row["id"]))]:
                    peer.proposal = ("schedule_"+op, args)
                    peer.result = None
                    answer = sdk.take(sdk.lib.dc_run(db, b"chat", cfg, b"Owned fixture", None))
                    assert answer["status"] == "completed"
                    if op == "list":
                        assert peer.result == []
                    else:
                        assert peer.result["code"] == "schedule_not_found"
                    assert run(root, "schedule-paused", "chat")["schedules"] == [paused]
                    assert detail(root, "chat", paused)["title"] == TITLE
        finally:
            peer.shutdown()
            worker.join()
    print("PASS model list, update and delete cannot see, change or remove a paused reminder")


def interruption(root):
    with model() as (peer, endpoint):
        setup(root, ["crash", "stop"], endpoint)
        cfg = dict(base_url=endpoint, model="owned-schedule-model", protocol="chat", stream=False,
                   desktop_profile_id="owner-profile", desktop_auth="none", desktop_tools="ask")
        row = create(root, "crash", "after", 1, prompt="Owned original chat")
        helper = Path(__file__).with_name("desktop_schedule_delivery.py").resolve()
        # 复用真实消息已提交即退出的故障点，读取回执不能触发启动恢复。
        child = subprocess.run([sys.executable, "-B", str(helper), library, "--crash",
                                str(root), json.dumps(cfg), str(row["targetMs"])], timeout=25)
        assert child.returncode == 73 and not peer.calls
        running, = run(root, "schedule-history", "crash")["receipts"]
        assert running["state"] == "running" and running["id"] == row["id"]
        with store(root) as db:
            interrupted, = run(root, "schedule-history", "crash")["receipts"]
            assert interrupted == dict(running, state="interrupted")
            assert len(sdk.take(sdk.lib.dc_messages(db, b"crash"))) == 1
        stop = create(root, "stop", "after", 1, prompt="Owned original chat")
        peer.mode = "wait"
        try:
            with running_owner(root.parent, root) as owner:
                assert peer.started.wait(10)
                owner.terminate()
                assert owner.wait(timeout=10) == 0
        finally:
            peer.release.set()
        stopped, = run(root, "schedule-history", "stop")["receipts"]
        assert stopped["state"] == "stopped" and stopped["id"] == stop["id"]
        with running_owner(root.parent, root):
            time.sleep(1.1)
            assert run(root, "schedule-history", "stop")["receipts"] == [stopped]
            assert run(root, "schedule-history", "crash")["receipts"] == [interrupted]
            assert peer.calls == [("original", "user")]
    print("PASS crash after input commit, read without recovery, interrupted vs stopped receipts and no replay")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="qs-") as folder:
        base = Path(folder).resolve()
        os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_CONFIG_HOME=str(base),
                          XDG_DATA_HOME=str(base), XDG_CACHE_HOME=str(base), XDG_STATE_HOME=str(base),
                          NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        for case in (validation, lifecycle, identity_race, calendar, integrity):
            case(base/"a")
        page_limits(base/"b")
        gui_delivery(base/"c")
        owner_delivery(base/"d")
        protected_pause(base/"e")
        interruption(base/"f")
