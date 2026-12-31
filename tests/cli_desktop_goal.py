"""离线验证 Command 的共享目标设置，显式读取明细之外禁止回显目标正文。"""
from contextlib import closing
import json
import os
from pathlib import Path
import subprocess
import tempfile
from cli_desktop_controls import cli, sdk, data, encode
from desktop_fixture_sqlite import connect


def exercise(folder):
    root = Path(folder).resolve() / "profile"
    root.mkdir(mode=0o700)
    common = ("--identity", "local")
    text = "仅供本机的核对文本 · GOAL_FIXTURE 🐦\n下一步"
    secret = text.encode()

    def command(*cmd, code=0, stdin=b"", owner=common):
        p = subprocess.run([cli, "--desktop-data", str(root), "--json", *owner, *cmd],
                           cwd=folder, input=stdin, capture_output=True, timeout=15)
        assert p.returncode == code, (cmd, p.returncode, p.stderr[:180], p.stdout[:190])
        assert b"PRIVATE-DRAFT" not in p.stdout + p.stderr
        if "goal-detail" not in cmd or code:
            assert b"GOAL_FIXTURE" not in p.stdout + p.stderr
        if code == 0:
            result = json.loads(p.stdout)
            assert result["identity"] == "local" and result["chat"] == "qa"
            return result

    def ask(store, op, **kw):
        return data(sdk.dc_workspace_request(store, encode(dict(op=op, chat="qa", **kw))))

    def reopen():
        store = sdk.dc_open(os.fsencode(root))
        assert store
        try:
            current = ask(store, "goal.get")
            assert ask(store, "goal.rounds") == []
            assert ask(store, "chats.metadata", id="qa")["draft"] == "PRIVATE-DRAFT"
            assert ask(store, "permissions.get")["mode"] == "request"
            if current:
                assert current["activation"] == "disarmed"
            return current
        finally:
            sdk.dc_close(store)

    catalog, store = sdk.dc_identity_open(os.fsencode(root)), sdk.dc_open(os.fsencode(root))
    assert store and catalog
    try:
        assert sdk.dc_add_chat(store, b"qa", b"Query", b"")
        ask(store, "chats.update", id="qa", field="draft", value="PRIVATE-DRAFT")
        assert command("goal-detail", "qa")["goal"] is None
        command("--stdin", "goal-create", "qa", "4", stdin=secret, code=69)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)

    assert reopen() is None
    command("goal-detail", "qa", owner=(), code=64)
    command("goal-detail", "qa", owner=("--identity", "other"), code=69)
    command("goal-create", "qa", code=64)
    command("--stdin", "goal-create", "qa", "0", stdin=secret, code=64)
    for bad in (b"", b"   ", b"bad\x00text", b"\xff", b"x"*16385):
        command("--stdin", "goal-create", "qa", stdin=bad, code=64)
    assert reopen() is None
    first = command("--stdin", "goal-create", "qa", "5", stdin=secret)
    assert first["scheduled"] is False and "objective" not in first["goal"]
    g = first["goal"]
    ident = g["id"]
    assert g["revision"] == 1 and g["maxGoalRounds"] == 5 and g["phase"] == "active"
    detail = command("goal-detail", "qa")["goal"]
    assert detail == dict(g, objective=text)
    assert dict(detail, activation="disarmed") == reopen()
    assert command("goal", "qa")["goal"] == {k:v for k,v in g.items() if k != "id"}
    command("--stdin", "goal-create", "qa", stdin=secret, code=1)
    command("--revision", "1", "goal-pause", "qa", "goal-"+"a"*32, code=1)
    command("--revision", "2", "goal-pause", "qa", ident, code=1)
    command("goal-pause", "qa", ident, code=64)
    command("--revision", "1", "goal-edit", "qa", ident, code=64)
    assert reopen() == dict(detail, activation="disarmed")
    print("PASS explicit detail, private summary, unchanged on writer, identity, input and revision errors")

    def write(revision, op, *args, body=b""):
        flags = ["--stdin"] if body else []
        saved = command(*flags, "--revision", str(revision), "goal-"+op, "qa", ident, *args, stdin=body)
        assert saved["scheduled"] is False and saved["goal"]["revision"] == revision+1
        view = command("goal-detail", "qa")["goal"]
        assert {k:v for k,v in view.items() if k != "objective"} == saved["goal"]
        assert view["roundsStarted"] == 0 and dict(view, activation="disarmed") == reopen()
        return view

    assert write(1, "pause")["phase"] == "paused"
    assert write(2, "limit", "8")["maxGoalRounds"] == 8
    command("--revision", "2", "goal-resume", "qa", ident, code=1)
    change = write(3, "edit", "9", body=secret+b" updated")
    assert change["objective"] == text+" updated" and change["maxGoalRounds"] == 9
    assert write(4, "resume")["phase"] == "active"
    print("PASS create, pause, exact edit, limit, resume persisted with no round, no draft or mode change")

    store = sdk.dc_open(os.fsencode(root))
    assert store
    try:
        ask(store, "goal.clear", id=ident, revision=5)
        replacement = ask(store, "goal.create", objective="Replacement", maxGoalRounds=5)
        assert replacement["revision"] == 1 and replacement["id"] != ident
        command("--revision", "1", "goal-pause", "qa", replacement["id"], code=69)
    finally:
        sdk.dc_close(store)
    command("--revision", "1", "goal-pause", "qa", ident, code=1)
    assert reopen() == dict(replacement, activation="disarmed")
    print("PASS replacement with same revision rejects old ID, write lock respected, zero automatic dispatch")
    with closing(connect(root / "conversations.sqlite")) as db:
        original, = db.execute("SELECT state FROM chats WHERE id='qa'").fetchone()
        for state in (dict(active=True), dict(active=False, pending="unresolved"), dict(active=False, status=5)):
            with db:
                db.execute("UPDATE chats SET state=? WHERE id='qa'", (json.dumps(dict(version=2, **state)),))
            version = db.execute("PRAGMA data_version").fetchone()
            command("--revision", "1", "goal-pause", "qa", replacement["id"], code=1)
            assert db.execute("PRAGMA data_version").fetchone() == version
        with db:
            db.execute("UPDATE chats SET state=? WHERE id='qa'", (original,))
            db.execute("UPDATE chat_properties SET archived=1 WHERE chat='qa'")
        command("goal-detail", "qa", code=1)
        command("--revision", "1", "goal-pause", "qa", replacement["id"], code=1)
        with db:
            db.execute("UPDATE chat_properties SET archived=0 WHERE chat='qa'")
    assert reopen() == dict(replacement, activation="disarmed")
    print("PASS pending, active, unknown and archived excluded without a goal revision or a new run")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="goal-config-") as folder:
        exercise(folder)
