"""仅用合成目录、虚构登记和不存在的路径比较 macOS Command 与桌面服务。"""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import I, P, S, cli, data, encode, sdk
from desktop_fixture_sqlite import connect

sdk.dc_bind_identity.argtypes = [P, S]
sdk.dc_bind_identity.restype = I
LIST, SHOW, SAVE, REMOVE = ("remote-host-" + op for op in ("list", "show", "save", "remove"))
PUBLIC = ("name", "host", "port", "user", "revision")
PRIVATE = (b"private-reference", b"private-known", b"private-failure", b"private-message")


@contextmanager
def owner(root):
    catalog = sdk.dc_identity_open(bytes(root))
    store = sdk.dc_open(bytes(root))
    assert catalog and store
    try:
        yield catalog, store
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def workspace(store, op, **params):
    return data(sdk.dc_workspace_request(store, encode(dict(op=op, **params))))


def catalog_request(catalog, op, **params):
    return data(sdk.dc_identity_request(catalog, encode(dict(op=op, **params))))


def switch(root, *names):
    with owner(root) as (catalog, _):
        rows = catalog_request(catalog, "list")
        for name in names:
            epoch = next(row["epoch"] for row in rows if row["selected"])
            rows = catalog_request(catalog, "select", id=name, epoch=epoch)
            assert next(row["id"] for row in rows if row["selected"]) == name


def snapshot(root):
    # 仅在合成库上检查版本序列和代理表。跨库 SQLite 由现有辅助进程读取。
    with owner(root) as (_, store), closing(connect(root / "conversations.sqlite")) as db:
        rows = workspace(store, "remote_hosts.list")
        for table in ("ssh_broker_audit", "ssh_broker_audit_events", "ssh_broker_claims"):
            assert db.execute("SELECT count(*) FROM " + table).fetchone() == (0,)
        assert b"private-reference" not in encode(workspace(store, "config.list"))
        return rows, db.execute("SELECT id FROM remote_host_versions ORDER BY id").fetchall()


def fixture_sql(root, statement, params=()):
    with owner(root), closing(connect(root / "conversations.sqlite")) as db:
        db.execute(statement, params)
        db.commit()


def visible(row):
    return {key: row[key] for key in PUBLIC}


def page(rows, offset=0, limit=8, identity="local"):
    values = [visible(row) for row in rows[offset:offset + limit]]
    end = offset + len(values)
    return dict(identity=identity, hosts=values, total=len(rows), next_offset=end, has_more=end < len(rows))


def save_args(row, revision=0, keep=False):
    paths = ("keep-paths",) if keep else (row["identity"], row["known_hosts"])
    return ("--revision", revision, SAVE, row["name"], row["host"], row["port"], row["user"], *paths)


def remove_args(row):
    return ("--revision", row["revision"], REMOVE, row["name"])


def command(root, args, identity):
    flags = ["--identity", identity] if identity else []
    return [cli, "--desktop-data", str(root), "--json", *flags, *map(str, args)]


def result(args, rc, out, code):
    assert rc == code, (args, rc, out[:160])
    assert out.endswith(b"\n") and out.count(b"\n") == 1, (args, out[:160])
    assert all(value not in out for value in PRIVATE), args
    reply = json.loads(out)
    if code:
        assert set(reply) == {"status", "text"} and reply["status"] == "error", reply
    return reply


def run(root, *args, code=0, identity="local"):
    process = subprocess.run(command(root, args, identity), cwd=root.parent, input=b"save\nremove\n",
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
    assert all(value not in process.stderr for value in PRIVATE), args
    if code == 69:
        assert b"fixture.invalid" not in process.stdout + process.stderr
    return result(args, process.returncode, process.stdout, code)


def review(root, *args, current=None, proposal=None, identity="local", code=0, answer=None, during=None):
    # 严格限定为登记核对界面。核对身份、版本、旧值及提议值后才回应本地写入提示。
    show = args[0] == SHOW
    if show:
        assert args == (SHOW, current["name"], "paths") and answer is None and during is None
        name, revision, word = current["name"], current["revision"], None
    else:
        assert args[0] == "--revision" and args[2] in (SAVE, REMOVE)
        name, revision = args[3], args[1]
        word = b"save" if args[2] == SAVE else b"remove"
        assert bool(proposal) == (word == b"save") and bool(current) == (revision > 0)
    marker = b"Type " + word + b" to confirm [cancel] " if word else None
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(command(root, args, identity), cwd=root.parent, stdin=slave,
                              stdout=subprocess.PIPE, stderr=slave) as process:
            try:
                deadline, display = time.monotonic() + 20, b""
                while True:
                    ready = select.select([master, process.stdout], [], [], max(0, deadline - time.monotonic()))[0]
                    if master in ready:
                        display += os.read(master, 8192)
                        if marker and marker in display:
                            break
                    elif show and process.stdout in ready:
                        break
                    else:
                        raise AssertionError((args, process.poll(), display[:200]))
                assert f"Identity {identity}, registration {name}, revision {revision}.".encode() in display
                assert b"\x1b" not in display and "\u202e".encode() not in display
                for row in (current, proposal):
                    if row:
                        assert "{user}@{host} port {port}".format(**row).encode() in display
                        for key in ("identity", "known_hosts"):
                            assert row[key].replace("\u202e", "\\u202e").encode() in display
                if marker:
                    assert display.endswith(marker)
                    if during:
                        during()
                    os.write(master, word + b"\n" if answer is None else answer)
                output = process.communicate(timeout=20)[0]
                return result(args, process.returncode, output, code)
            finally:
                if process.poll() is None:
                    process.kill()
    finally:
        os.close(master)
        os.close(slave)


def confirmed(root, proposal, current=None, keep=False, identity="local"):
    version = current["revision"] if current else 0
    response = review(root, *save_args(proposal, version, keep), current=current,
                      proposal=proposal, identity=identity)
    record = dict(proposal, revision=response["registration"]["revision"])
    assert record["revision"] > version
    assert response == dict(identity=identity, registration=visible(record))
    return record


def cold(root, target):
    root.mkdir(mode=0o700)
    with owner(root) as (catalog, store):
        run(root, LIST, code=69)
        assert sdk.dc_bind_identity(store, b"local")
        catalog_request(catalog, "create", id="other", name="第二个身份", kind="person", members=[])
        assert run(root, LIST) == page([])
        run(root, SHOW, target["name"], code=1)
        review(root, *save_args(target), proposal=target, code=69)
        with closing(connect(root / "conversations.sqlite")) as db:
            assert not db.execute("SELECT 1 FROM sqlite_master WHERE name='remote_hosts'").fetchone()
    initial = confirmed(root, target)
    assert snapshot(root) == ([initial], [(initial["revision"],)])
    with owner(root) as (_, store):
        assert workspace(store, "remote_hosts.list") == [initial]
        assert run(root, LIST) == page([initial])
        expected = dict(identity="local", registration=visible(initial))
        assert run(root, SHOW, target["name"]) == expected
        assert review(root, SHOW, target["name"], "paths", current=initial) == expected
        review(root, *remove_args(initial), current=initial, code=69)
    assert snapshot(root)[0] == [initial]
    print("PASS unbound rejection, cold read without DDL, CLI create, SDK and CLI views under writer lease")
    return initial


def invalid(root, target, current):
    state = snapshot(root)
    v = current["revision"]
    edit = save_args(target, v)
    remove = remove_args(current)
    for option in ("--terminal-approval", "--chat-permissions"):
        rejected = subprocess.run(command(root, (option, *edit), "local"), cwd=root.parent,
                                  input=b"save\n", stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        assert rejected.returncode == 64
        assert all(value not in rejected.stdout + rejected.stderr for value in PRIVATE)
    # 两个可交互的终端也不能分别收到确认和私有路径。
    input_master, reader = pty.openpty()
    output_master, writer = pty.openpty()
    try:
        assert os.ttyname(reader) != os.ttyname(writer)
        for args in ((SHOW, current["name"], "paths"), edit, remove):
            rejected = subprocess.run(command(root, args, "local"), cwd=root.parent, stdin=reader,
                                      stdout=subprocess.PIPE, stderr=writer, timeout=20)
            result(args, rejected.returncode, rejected.stdout, 64)
            assert not select.select([output_master], [], [], 0)[0]
    finally:
        for fd in (input_master, reader, output_master, writer):
            os.close(fd)
    for args in ((LIST,), (SHOW, target["name"]), edit, remove):
        run(root, *args, code=64, identity=None)
        run(root, *args, code=69, identity="other")
        run(root, "--stdin", *args, code=64)
    for args in ((LIST, 129), (LIST, 0, 129), (LIST, "1x"), (LIST, 0, 0), (LIST, 0, 1, 2),
                 (SHOW,), (SHOW, "bad/name"), (SHOW, target["name"], "paths"),
                 (SHOW, target["name"], "json"), ("--revision", 0, LIST),
                 ("--revision", 0, SHOW, target["name"]), ("--revision", 0, REMOVE, target["name"]),
                 ("--revision", 0, SAVE, "new", "fixture.invalid", 22, "test", "keep-paths"),
                 ("--revision", 1, REMOVE, target["name"], "extra"), edit[2:], remove[2:],
                 edit, remove, (*edit, "extra"), edit[:-1], ("remote-host-raw", "private-message"),
                 ("--config", "unused", LIST), ("--permissions", "agent", LIST),
                 ("--approval-default", "yes", LIST)):
        run(root, *args, code=64)
    for key, values in (
        ("name", ("", "-alias", "bad name", "a/b", "a" * 65, "别名")),
        ("host", ("", "private-message@invalid", "-flag", "bad host", "bad\nname", "z" * 1024)),
        ("user", ("", "-name", "bad@user", "bad user", "a" * 1024)),
        ("port", (0, -1, 65536, "2.0", "+1", "1 ", "00000000001")),
        ("identity", ("", "relative", "~/private-reference", "/$HOME/private-reference",
                      "/a b", "/a\tb", "/a\\b", "/x'y", "/a%h", "/" + "a" * 1023)),
        ("known_hosts", ("", "relative", "~/private-known", "/a b", "/a\nb", '/a"b', "/a%h")),
    ):
        for value in values:
            invalid_target = dict(target, name="new.invalid")
            invalid_target[key] = value
            failure = run(root, *save_args(invalid_target), code=64)
            assert "interactive terminal" not in failure["text"], (key, value)
    for args in (save_args(target), save_args(target, v + 1), ("--revision", v, REMOVE, "absent"),
                 ("--revision", v + 1, REMOVE, target["name"]), save_args(dict(target, name="absent"), v, True)):
        run(root, *args, code=69)
    for answer in (b"\n", b"yes\n", b"remove\n", b"save \n", b"save\x00\n"):
        review(root, *edit, current=current, proposal=target, code=1, answer=answer)
    review(root, *remove, current=current, code=1, answer=b"save\n")
    assert state == snapshot(root)
    print("PASS grammar, identity, ports, literal paths, options, stale revisions, no pipes or split terminals")


def conflicts(root, target, current):
    initial = snapshot(root)
    remove = remove_args(current)
    review(root, *remove, current=current, code=69, during=lambda: switch(root, "other", "local"))
    lock = root / "guest.locked"
    review(root, *remove, current=current, code=69, during=lambda: lock.touch(mode=0o600))
    try:
        run(root, LIST, code=69)
        run(root, *remove, code=69)
    finally:
        lock.unlink()
    assert snapshot(root) == initial
    # 只占用数据写者，允许 CLI 取得目录写锁，核验第二级租约失败时释放第一级。
    store = sdk.dc_open(bytes(root))
    assert store
    try:
        review(root, *remove, current=current, code=69)
        assert run(root, LIST) == page([current])
    finally:
        sdk.dc_close(store)
    assert snapshot(root) == initial
    # 保持同一版本，仅变更隐去的路径，验证确认后的整行比较。
    patch = "UPDATE remote_hosts SET known_hosts=? WHERE name=?"

    def overwrite():
        fixture_sql(root, patch, (current["known_hosts"] + ".changed", current["name"]))

    edit = dict(target, host="[2001:db8::1]", port=65535)
    review(root, *save_args(edit, current["revision"], True), current=current, proposal=edit,
           during=overwrite, code=69)
    assert snapshot(root) == ([dict(current, known_hosts=current["known_hosts"] + ".changed")], initial[1])
    fixture_sql(root, patch, (current["known_hosts"], current["name"]))
    competing = dict(target, user="gui.user", port=1)

    def gui_edit():
        with owner(root) as (_, store):
            workspace(store, "remote_hosts.save", host=competing, expectedRevision=current["revision"])

    review(root, *remove, current=current, during=gui_edit, code=69)
    changed = snapshot(root)[0][0]
    assert changed == dict(competing, revision=changed["revision"]) and changed["revision"] > current["revision"]
    run(root, *remove, code=69)
    assert run(root, SHOW, current["name"]) == dict(identity="local", registration=visible(changed))
    kept = confirmed(root, edit, changed, keep=True)
    assert snapshot(root)[0] == [kept]
    new = dict(target, identity=target["identity"] + ".新\u202e", known_hosts=target["known_hosts"] + ".新")
    saved = confirmed(root, new, kept)
    assert snapshot(root)[0] == [saved]
    assert review(root, SHOW, saved["name"], "paths", current=saved)["registration"] == visible(saved)
    print("PASS epoch, guest lock, path-only and GUI edits during review, IPv6, ports 1/65535, keep and replace paths")
    return saved


def competing_name(root, target):
    new = dict(target, name="concurrent")
    rival = dict(new, user="gui")

    def add():
        with owner(root) as (_, store):
            workspace(store, "remote_hosts.save", host=rival, expectedRevision=0)

    review(root, *save_args(new), proposal=new, code=69, during=add)
    rows, versions = snapshot(root)
    winner = next(row for row in rows if row["name"] == new["name"])
    assert winner == dict(rival, revision=winner["revision"])

    def delete():
        with owner(root) as (_, store):
            workspace(store, "remote_hosts.remove", name=new["name"], expectedRevision=winner["revision"])

    review(root, *save_args(new, winner["revision"]), current=winner, proposal=new, code=69, during=delete)
    assert snapshot(root) == ([row for row in rows if row != winner], versions)
    print("PASS same-name creation and removal during review, no overwrite or resurrection")


def transactions(root, target, current):
    initial = snapshot(root)
    for event in ("UPDATE", "DELETE"):
        fixture_sql(root, "CREATE TRIGGER refuse_change BEFORE " + event +
                    " ON remote_hosts BEGIN SELECT RAISE(ABORT,'private-failure'); END")
        if event == "UPDATE":
            failure = review(root, *save_args(target, current["revision"]), current=current, proposal=target, code=1)
        else:
            failure = review(root, *remove_args(current), current=current, code=1)
        assert failure["text"] == "remote host registration write failed"
        assert snapshot(root) == initial
        fixture_sql(root, "DROP TRIGGER refuse_change")
    # 让数据库丢弃移除操作，服务会返回成功。命令必须依照读回的事实报告失败。
    fixture_sql(root, "CREATE TRIGGER retain BEFORE DELETE ON remote_hosts BEGIN SELECT RAISE(IGNORE); END")
    failure = review(root, *remove_args(current), current=current, code=1)
    assert "cannot verify" in failure["text"] and snapshot(root) == initial
    fixture_sql(root, "DROP TRIGGER retain")
    removed = review(root, *remove_args(current), current=current)
    assert removed == dict(identity="local", removed=current["name"], revision=current["revision"])
    assert snapshot(root) == ([], initial[1])
    run(root, SHOW, target["name"], code=1)
    saved = confirmed(root, target)
    assert saved["revision"] > current["revision"] and snapshot(root)[0] == [saved]
    run(root, *remove_args(current), code=69)
    print("PASS rolled back failed edits and deletions, ignored-delete readback, remove and recreate with new revision")
    return saved


def isolation(root, target, current):
    other = root / "Identities" / "other"
    with owner(other) as (_, store):
        assert sdk.dc_bind_identity(store, b"other")
        run(other, LIST, code=69)
    switch(root, "other")
    run(root, LIST, code=69)
    run(root, *remove_args(current), code=69)
    assert run(root, LIST, identity="other") == page([], identity="other")
    alternate = confirmed(root, dict(target, user="second"), identity="other")
    assert run(root, SHOW, target["name"], identity="other") == dict(identity="other", registration=visible(alternate))
    assert snapshot(other)[0] == [alternate]
    switch(root, "local")
    assert run(root, LIST) == page([current]) and snapshot(root)[0] == [current]
    assert snapshot(other)[0] == [alternate]
    print("PASS two persisted owners, same alias, only the selected owner is readable and writable")


def capacity(root, target):
    with owner(root) as (_, store):
        for number in reversed(range(126)):
            row = dict(target, name=f"entry-{number:03d}")
            workspace(store, "remote_hosts.save", host=row, expectedRevision=0)
        rows = workspace(store, "remote_hosts.list")
        assert len(rows) == 127 and [r["name"] for r in rows] == sorted(r["name"] for r in rows)
        assert run(root, LIST) == page(rows)
        assert run(root, LIST, 8, 5) == page(rows, 8, 5)
    final = dict(target, name="F" * 64)
    overflow = dict(target, name="overflow")

    def fill():
        with owner(root) as (_, store):
            workspace(store, "remote_hosts.save", host=final, expectedRevision=0)

    review(root, *save_args(overflow), proposal=overflow, during=fill, code=1)
    state = snapshot(root)
    assert len(state[0]) == 128 and run(root, LIST, 0, 128) == page(state[0], 0, 128)
    assert run(root, LIST, 128) == page(state[0], 128)
    run(root, *save_args(overflow), code=1)
    assert snapshot(root) == state
    last = next(row for row in state[0] if row["name"] == final["name"])
    edited = confirmed(root, dict(final, user="at-capacity"), last, keep=True)
    assert edited in snapshot(root)[0]
    review(root, *remove_args(edited), current=edited)
    created = confirmed(root, overflow)
    rows = snapshot(root)[0]
    assert len(rows) == 128 and created in rows and edited not in rows
    print("PASS sorted pages, max alias, concurrent 128th create, 129th rejected, full-list edit and slot reuse")


def corrupt(root, target):
    # 故障样本仅在独立合成库，避免损坏当成空列表、非法文本截断或版本取整后继续写。
    root.mkdir(mode=0o700)
    with owner(root) as (_, store):
        assert sdk.dc_bind_identity(store, b"local")
        saved = workspace(store, "remote_hosts.save", host=target, expectedRevision=0)
    for key, value in (("host", "invalid host"), ("identity", "relative"), ("revision", -1),
                       ("host", "forged.invalid\x00private-message"), ("revision", 1.5), ("port", 22.5),
                       ("revision", saved["revision"] + 100), ("identity", b"/private-reference"),
                       ("known_hosts", target["known_hosts"] + "\x00private-message")):
        fixture_sql(root, f"UPDATE remote_hosts SET {key}=?", (value,))
        for args in ((LIST,), (SHOW, target["name"]), remove_args(saved)):
            failure = run(root, *args, code=1)
            assert failure["text"] == "remote host registrations unavailable"
        fixture_sql(root, f"UPDATE remote_hosts SET {key}=?", (saved[key],))
    assert snapshot(root)[0] == [saved]
    # 模拟丢失唯一约束的迁移残表。不能按第一条同名记录的确认移除多条。
    fixture_sql(root, "ALTER TABLE remote_hosts RENAME TO original_hosts")
    fixture_sql(root, "CREATE TABLE remote_hosts AS SELECT * FROM original_hosts")
    fixture_sql(root, "INSERT INTO remote_hosts SELECT * FROM original_hosts")
    run(root, LIST, code=1)
    run(root, *remove_args(saved), code=1)
    assert snapshot(root)[0] == [saved, saved]
    fixture_sql(root, "ALTER TABLE remote_hosts RENAME COLUMN host TO stale")
    run(root, LIST, code=1)
    print("PASS invalid text, NUL, fractional or unknown revision, bad port, duplicate alias and broken table rejected")


def main():
    assert sys.platform == "darwin" and len(sys.argv) == 3
    with tempfile.TemporaryDirectory(prefix="dunlin-remote-settings-") as folder:
        base = Path(folder).resolve()
        for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
                    "XDG_CACHE_HOME", "TMPDIR"):
            os.environ[key] = str(base)
        help_text = subprocess.check_output([cli, "--help"], cwd=base, timeout=20)
        for name in (LIST, SHOW, SAVE, REMOVE):
            assert name.encode() in help_text
        root = base / "domain"
        target = dict(name="F.test_1-2", host="fixture.invalid", port=22, user="test-user",
                      identity=str(base / "absent" / "private-reference"),
                      known_hosts=str(base / "absent" / "private-known"))
        current = cold(root, target)
        invalid(root, target, current)
        current = conflicts(root, target, current)
        competing_name(root, target)
        current = transactions(root, target, current)
        isolation(root, target, current)
        capacity(root, target)
        corrupt(base / "broken", target)
        assert not (base / "absent").exists()
        print("PASS macOS remote host settings CLI + desktop SDK, synthetic references, no broker rows")


if __name__ == "__main__":
    main()
