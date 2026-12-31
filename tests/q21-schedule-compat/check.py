"""独立进程交替读写隔离库。Python 只观测落盘结果、准备反例和控制崩溃点。"""
from contextlib import closing
import fcntl
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys

if not __debug__:
    raise RuntimeError("必须开启断言")
work = Path(sys.argv[1]).resolve()
assert work.parent == Path(".tmp/q21-compat").resolve()
bin_dir = work / "bin"
data = work / "data" / "cases"
data.mkdir()
prepare, restore = "prepare-downgrade", "restore-upgrade"
marks = "dunlin_schedule_compat_paused_v1"
meta = "dunlin_schedule_compat_v1"
calls = 0


def call(binary, args, code=0, fault=None, cwd=data):
    global calls
    env = os.environ.copy()
    env.pop("Q21_FAULT", None)
    if fault:
        env["Q21_FAULT"] = fault
    p = subprocess.run([str(bin_dir / binary)] + list(map(str, args)), cwd=str(cwd), env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=25)
    calls += 1
    assert b"PRIVATE_" not in p.stdout + p.stderr and b"secret" not in p.stdout + p.stderr
    assert p.returncode == code, (binary, args, code, p.returncode, p.stdout, p.stderr)
    if fault:
        assert ("fault=" + fault).encode() in p.stderr
    if not code:
        assert not p.stderr, p.stderr
    else:
        assert not p.stdout and p.stderr, (binary, args)
    return (p.stderr if code else p.stdout).decode()


def tool(db, op, error=None, fault=None, **expected):
    code = -signal.SIGKILL if fault in ("partial", "before", "after") else (1 if error else 0)
    args = [op] + (["--all-identities"] if op in (prepare, restore) else []) + [db]
    result = call("fault" if fault else "schedule-compat", args, code, fault)
    if code:
        if error:
            assert (error + ":") in result, result
        return
    values = dict(pair.split("=") for pair in result.split())
    assert set(values) == set("mode paused held skipped converted running unpublished unknown".split())
    for key, value in expected.items():
        assert values[key] == str(value), (op, key, value, values)
    return values


def rows(db, sql):
    with closing(sqlite3.connect(str(db))) as c:
        return c.execute(sql).fetchall()


def write(db, sql):
    with closing(sqlite3.connect(str(db))) as c:
        c.executescript(sql)


def snapshot(db):
    # 不比较页布局，逐列核对业务行、迁移标记、索引和所有触发器。
    with closing(sqlite3.connect(str(db))) as c:
        schema = c.execute("SELECT type,name,sql FROM sqlite_master ORDER BY type,name").fetchall()
        return [schema] + [c.execute('SELECT * FROM "' + name + '" ORDER BY rowid').fetchall()
                           for kind, name, _ in schema if kind == "table"]


def history(db):
    return (rows(db, "SELECT * FROM session_schedule_receipts ORDER BY run"),
            rows(db, "SELECT * FROM host_sources ORDER BY seq"))


def records(db):
    return rows(db, "SELECT * FROM session_schedules ORDER BY identity,id")


def seeded(label, lang="c", journal="delete"):
    db = data / (label + ".sqlite")
    assert not db.exists()
    version = call("fixed-" + lang + "-peer", ["seed", db])
    if label.startswith("roundtrip-"):
        print(lang, version.strip())
    assert rows(db, "PRAGMA journal_mode=" + journal) == [(journal,)]
    call("current-" + lang + "-peer", ["pause", db])
    return db


def unchanged_error(db, op, error=None):
    before = snapshot(db)
    tool(db, op, error=error or "write")
    assert snapshot(db) == before, op


def original(lang):
    folder = data / ("original-" + lang)
    folder.mkdir()
    old, new = "fixed-" + lang + "-original", "current-" + lang + "-original"
    layout = call(old, ["layout"], cwd=folder)
    assert layout == call(new, ["layout"], cwd=folder)
    print(lang, layout.strip())
    for program, cmd in ((old, "create"), (new, "pause"), (old, "rollback"),
                         (new, "cancel"), (old, "reopen")):
        print(call(program, [cmd], cwd=folder).strip())


def round_trip(lang, other):
    db = seeded("roundtrip-" + lang, lang)
    before, log = records(db), history(db)
    tool(db, "check-current", mode="current", paused=5, unknown=1)
    unchanged_error(db, "check-legacy", "mode")
    unchanged_error(db, restore, "mode")
    tool(db, prepare, mode="legacy", converted=5, paused=0, held=5, unknown=1)
    assert records(db) == [r[:-1] + (2 if r[-1] == 4 else r[-1],) for r in before]
    assert "PRIVATE_" not in str(rows(db, "SELECT * FROM " + marks))
    checkpoint = snapshot(db)
    tool(db, "check-legacy", mode="legacy", held=5, skipped=0)
    tool(db, prepare, converted=0, held=5)
    unchanged_error(db, "check-current", "mode")
    print(call("fixed-" + other + "-peer", ["check", db]).strip())
    assert snapshot(db) == checkpoint
    print(call("fixed-" + lang + "-peer", ["cancel", db]).strip())
    call("fixed-" + other + "-peer", ["after", db])
    tool(db, prepare, mode="legacy", held=4, skipped=1, converted=0)
    tool(db, restore, mode="current", paused=4, converted=4, skipped=1)
    after = records(db)
    for a, b in zip(before, after):
        if a[2] == "drop":
            assert b[6] == 3 and b[-1] == 3 and a[:6] + a[7:9] == b[:6] + b[7:9]
        elif a[2] == "future":
            assert b[6] == 2 and a[:6] + a[7:] == b[:6] + b[7:]
        else:
            assert a == b
    assert len(before) == len(after)
    checkpoint = snapshot(db)
    tool(db, restore, paused=4, converted=0, held=0)
    print(call("current-" + other + "-peer", ["after", db]).strip())
    assert snapshot(db) == checkpoint
    tool(db, prepare, converted=4, held=4, skipped=0)
    call("fixed-" + lang + "-peer", ["after", db])
    tool(db, restore, converted=4, skipped=0)
    call("current-" + lang + "-peer", ["after", db])
    assert records(db) == after and history(db) == log
    print("PASS", lang, "->", other, "two cycles, exact cancel and active edit preserved, no replay")


def legacy_delivery():
    db = seeded("real-delivery")
    tool(db, prepare, held=5)
    call("fixed-c-peer", ["deliver", db])
    call("fixed-cpp-peer", ["delivered", db])
    log = history(db)
    assert len(log[0]) == len(log[1]) == 3 and log[1][-1] == (3, "other-run")
    tool(db, "check-legacy", held=5, skipped=0)
    tool(db, restore, converted=5)
    call("current-c-peer", ["delivered", db])
    tool(db, prepare, held=5)
    call("fixed-c-peer", ["delivered", db])
    tool(db, restore, converted=5)
    call("current-cpp-peer", ["delivered", db])
    assert history(db) == log
    print("PASS .1 admitted one unrelated occurrence, real exhaustion stays terminal across two cycles")


def replace_cases():
    for mode in ("OFF", "ON"):
        db = seeded("replace-" + mode)
        log = history(db)
        tool(db, prepare, held=5)
        with closing(sqlite3.connect(str(db))) as c:
            c.execute("PRAGMA recursive_triggers=" + mode)
            # 即便替换后的键、版本、目标、正文和 rowid 完全相同，也不能恢复旧暂停。
            c.execute("INSERT OR REPLACE INTO session_schedules(rowid,identity,session,id,title,prompt,"
                      "rule,revision,target_ms,recurring,state) SELECT rowid,* FROM session_schedules"
                      " WHERE identity='Alice' AND id='keep'")
            c.execute("UPDATE session_schedules SET prompt='changed' WHERE id='again'")
            c.execute("UPDATE session_schedules SET prompt='别重放' WHERE id='again'")
            c.execute("DELETE FROM session_schedules WHERE id='other'")
            c.execute("UPDATE session_schedules SET session='new',state=1,revision=9 WHERE id='drop'")
            c.commit()
        tool(db, "check-legacy", held=1, skipped=4)
        current = records(db)
        tool(db, restore, converted=1, skipped=4, paused=1)
        assert records(db) == [r[:-1] + (4,) if r[:3] == ("Bob", "rest", "keep") else r for r in current]
        assert history(db) == log
        print("PASS recursive_triggers=" + mode, "identical replacement, changed back, deleted, new owner row")

    db = seeded("guard")
    tool(db, prepare)
    before = snapshot(db)
    write(db, "UPDATE session_schedules SET title=title WHERE id='keep'")
    assert snapshot(db) == before
    for sql in ("UPDATE session_schedules SET state=4 WHERE id='due'",
                "UPDATE OR IGNORE session_schedules SET state=4 WHERE id='keep'",
                "INSERT INTO session_schedules VALUES('Eve','test','foreign','x','x','x',1,60000,0,4)"):
        try:
            write(db, sql)
            assert False, sql
        except sqlite3.IntegrityError as e:
            assert "schedule_upgrade_required" in str(e), e
        assert snapshot(db) == before
    write(db, "BEGIN; DELETE FROM session_schedules WHERE id='keep'; ROLLBACK;")
    assert snapshot(db) == before
    tool(db, restore, converted=5, skipped=0)
    write(db, "UPDATE session_schedules SET state=4,revision=revision+1 WHERE id='due'")
    tool(db, "check-current", paused=6)
    print("PASS no-op write, rollback of marker retirement, guards block state=4 until explicit restore")


def crash_cases():
    for journal in ("delete", "wal"):
        db = seeded("crash-" + journal, journal=journal)
        before, log = records(db), history(db)
        initial = snapshot(db)
        tool(db, prepare, fault="full", error="write")
        assert snapshot(db) == initial
        print("PASS", journal, "SQLITE_FULL leaves no migration objects or partial state")
        for op in (prepare, restore):
            checkpoint = snapshot(db)
            tool(db, op, fault="commit-veto", error="commit")
            assert snapshot(db) == checkpoint
            for point in ("partial", "before"):
                tool(db, op, fault=point)
                # 由只查询状态的工具首次冷开。SQLite 自己处理热日志，不移动旁文件。
                tool(db, "status", mode="current" if op == prepare else "legacy")
                assert snapshot(db) == checkpoint
                call(("current" if op == prepare else "fixed") + "-c-peer", ["check", db])
            tool(db, op, fault="after")
            tool(db, "status", mode="legacy" if op == prepare else "current")
            call(("fixed" if op == prepare else "current") + "-cpp-peer", ["check", db])
            tool(db, op, converted=0, held=5 if op == prepare else 0)
            assert history(db) == log
            print("PASS", journal, op, "commit veto, SIGKILL mid-update and before/after COMMIT, idempotent retry")
        assert records(db) == before


def conflicts():
    db = seeded("conflict", journal="wal")
    write(db, "CREATE TABLE dunlin_file_inputs(storage TEXT PRIMARY KEY NOT NULL,previous TEXT NOT NULL,"
              "checkpoint BLOB NOT NULL,digest TEXT NOT NULL)")
    for op in (prepare, restore):
        before = snapshot(db)
        check = "check-current" if op == prepare else "check-legacy"
        with closing(sqlite3.connect(str(db))) as c:
            c.execute("BEGIN IMMEDIATE")
            tool(db, op, error="busy")
            tool(db, check, error="busy")
            c.rollback()
        for name in ("identities.lock", "desktop.lock"):
            with (data / name).open("a+b") as lease:
                fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
                tool(db, op, error="lease")
                tool(db, check, error="lease")
        assert snapshot(db) == before
        write(db, "INSERT INTO dunlin_file_inputs VALUES('private','pending',x'FF','secret')")
        tool(db, "status", unpublished=1)
        unchanged_error(db, check, "pending")
        unchanged_error(db, op, "pending")
        write(db, "DELETE FROM dunlin_file_inputs; UPDATE session_schedule_receipts SET state=1 WHERE run='once'")
        tool(db, "status", running=1)
        unchanged_error(db, check, "pending")
        unchanged_error(db, op, "pending")
        write(db, "UPDATE session_schedule_receipts SET state=2 WHERE run='once'")
        assert snapshot(db) == before
        for action in ("SELECT RAISE(ABORT,'PRIVATE_BODY')", "SELECT RAISE(IGNORE)",
                       "DELETE FROM host_sources", "UPDATE session_schedules SET target_ms=0"):
            write(db, "CREATE TRIGGER protect BEFORE UPDATE OF state ON session_schedules "
                  "WHEN OLD.id='again' BEGIN " + action + "; END")
            unchanged_error(db, op, "write")
            write(db, "DROP TRIGGER protect")
        assert snapshot(db) == before
        tool(db, op, converted=5)
        print("PASS", op, "SQLite/identity/desktop locks, pending file, running receipt, four trigger failures")

    nested = data / "Identities" / "second"
    nested.mkdir(parents=True)
    other = nested / "conversations.sqlite"
    call("fixed-c-peer", ["seed", other])
    with (data / "identities.lock").open("rb") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        unchanged_error(other, prepare, "lease")
    tool(other, prepare, converted=0, held=0)
    tool(other, restore, converted=0)
    print("PASS nested identity lease, store without paused records")

    db = seeded("cascade")
    write(db, "DELETE FROM session_schedule_receipts; DELETE FROM session_schedules WHERE NOT"
          " (identity='Alice' AND id='keep'); CREATE UNIQUE INDEX by_state ON session_schedules(state);"
          "CREATE TABLE effects(state INTEGER REFERENCES session_schedules(state) ON UPDATE CASCADE);"
          "INSERT INTO effects VALUES(4)")
    unchanged_error(db, prepare, "write")
    write(db, "DELETE FROM effects")
    tool(db, prepare, converted=1)
    write(db, "INSERT INTO effects VALUES(2)")
    unchanged_error(db, restore, "write")
    print("PASS foreign key cascade rejected in both directions, unrelated rows unchanged")


def damage():
    cases = [
        ("ALTER TABLE session_schedules ADD COLUMN unexpected TEXT", "schema"),
        ("UPDATE session_schedules SET state=5 WHERE id='due'", "record"),
        ("UPDATE session_schedules SET revision=1.5 WHERE id='keep'", "record"),
        ("UPDATE session_schedules SET prompt='hidden'||char(0)||'secret' WHERE id='keep'", "record"),
        ("UPDATE session_schedules SET identity='bad/id' WHERE id='again'", "record"),
        ("UPDATE session_schedule_receipts SET state=9 WHERE run='once'", "record"),
        ("CREATE TABLE dunlin_file_inputs(wrong TEXT)", "record"),
        ("CREATE TABLE " + marks + "(x INTEGER)", "metadata"),
        ("CREATE VIEW dunlin_schedule_compat_v2 AS SELECT 0", "metadata"),
    ]
    for i, (sql, error) in enumerate(cases):
        db = seeded("invalid-" + str(i))
        write(db, sql)
        unchanged_error(db, prepare, error)
    print("PASS", len(cases), "bad schema, unknown state, invalid field, receipt and namespace collision")
    changes = [
        ("DROP TABLE " + marks, "metadata"),
        ("DELETE FROM " + meta, "metadata"),
        ("DELETE FROM " + marks + " WHERE id='keep'", "marker"),
        ("UPDATE " + marks + " SET digest='bad'", "marker"),
        ("UPDATE " + marks + " SET session='other' WHERE id='again'", "marker"),
        ("UPDATE " + marks + " SET target_ms=1", "marker"),
        ("UPDATE " + marks + " SET revision=3", "marker"),
        ("UPDATE " + meta + " SET mapped=4", "marker"),
        ("UPDATE " + meta + " SET skipped=1", "marker"),
        ("DROP TRIGGER dunlin_schedule_compat_insert_v1", "metadata"),
        ("DROP TRIGGER dunlin_schedule_compat_update_v1; CREATE TRIGGER dunlin_schedule_compat_update_v1 "
         "AFTER UPDATE ON session_schedules BEGIN SELECT 1; END", "metadata"),
        ("CREATE TRIGGER protect AFTER DELETE ON " + marks + " BEGIN DELETE FROM host_sources; END", "metadata"),
        ("DROP TRIGGER dunlin_schedule_compat_delete_v1", "metadata"),
    ]
    for i, (sql, error) in enumerate(changes):
        db = seeded("broken-" + str(i))
        tool(db, prepare)
        write(db, sql)
        for op in (restore, prepare, "check-legacy"):
            unchanged_error(db, op, error)
    print("PASS", len(changes), "metadata/table/guard mutations rejected on both transitions and startup")
    db = seeded("lost-trigger")
    tool(db, prepare)
    guard, = rows(db, "SELECT sql FROM sqlite_master WHERE name='dunlin_schedule_compat_update_v1'")[0]
    write(db, "DROP TRIGGER dunlin_schedule_compat_update_v1; "
          "UPDATE session_schedules SET prompt='different' WHERE id='keep';" + guard)
    unchanged_error(db, restore, "marker")
    print("PASS changed content despite matching identity, session, revision, target and restored trigger")
    write(db, "DROP TRIGGER dunlin_schedule_compat_update_v1; "
          "UPDATE session_schedules SET state=4 WHERE id='keep';" + guard)
    unchanged_error(db, restore, "mixed")
    unchanged_error(db, prepare, "mixed")
    print("PASS unexpected paused value during legacy mode blocks both transitions")


def boundaries():
    missing = data / "missing.db"
    tool(missing, prepare, error="open")
    assert not missing.exists()
    unrelated = data / "unrelated.db"
    write(unrelated, "CREATE TABLE chats(id TEXT PRIMARY KEY)")
    unchanged_error(unrelated, prepare, "schema")
    link = data / "link"
    link.symlink_to(unrelated)
    tool(link, prepare, error="open")
    duplicate = data / "other-link"
    os.link(str(unrelated), str(duplicate))
    tool(unrelated, prepare, error="open")
    corrupt = data / "bad.db"
    corrupt.write_bytes(b"not a SQLite database")
    assert call("schedule-compat", [prepare, "--all-identities", corrupt], code=1)
    assert corrupt.read_bytes() == b"not a SQLite database"
    for args in ([], [prepare, missing], [restore, "--force", missing], ["check-legacy", "one", "two"]):
        call("schedule-compat", args, code=64)
    tool(":memory:", prepare, error="open")
    print("PASS usage, wrong database, links, missing, non-file, damaged bytes; no implicit creation")

    db = seeded("large")
    with closing(sqlite3.connect(str(db))) as c:
        with c:
            c.executemany("INSERT INTO session_schedules VALUES(?,?,?,?,?,?,?,?,?,4)",
                          (("X" * 64, "S" * 64, str(i).zfill(64), "X" * 480, "Y" * (262144 if i == 0 else 1),
                            "Z" * 32768, 2**63 - 1, -62135596800000 if i else 253402300799999, 1)
                           for i in range(65)))
    before = records(db)
    tool(db, prepare, held=70, converted=70)
    tool(db, restore, paused=70, converted=70)
    assert records(db) == before
    print("PASS 70 paused, 64-byte IDs, maximum revision/title/prompt/rule, both time limits")


for source, destination in (("c", "cpp"), ("cpp", "c")):
    original(source)
    round_trip(source, destination)
legacy_delivery()
replace_cases()
crash_cases()
conflicts()
damage()
boundaries()
print("PASS", calls, "checked subprocess exits including expected errors and SIGKILL")
