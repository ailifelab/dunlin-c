#!/usr/bin/env python3
"""Exercise an open history source during Settings chat deletion on macOS.

Pass a Debug app bundle, its AX driver (dump/front/set/press), and a new
evidence directory. The fixture uses an owned data root and imported synthetic
transcripts, launches only its own PID, and blocks all app network access.
--expect-stale records the old app's failure. The default asserts withdrawal.
--lock-index holds a real write lock to exercise deferred cache cleanup.
"""
import argparse
from contextlib import closing, nullcontext
import ctypes
from hashlib import sha256
import os
from pathlib import Path
import sqlite3
import subprocess
from tempfile import TemporaryDirectory
import time

from desktop_skill_draft_management import SDK, wire


TARGET = "owned-delete"
SURVIVOR = "owned-retain"
QUERY = "HistoryFixture"
ORIGINAL = QUERY + " deleted original message"
NEIGHBOR = "Owned deleted adjacent message"
RETAINED = QUERY + " retained original message"


def seed(library, root):
    sdk = SDK(library)
    for name, argtypes in (
        ("dc_bind_identity", [ctypes.c_void_p, ctypes.c_char_p]),
        ("dc_transcript_restore", [ctypes.c_void_p] + [ctypes.c_char_p] * 3),
        ("dc_index_pending", [ctypes.c_void_p, ctypes.c_uint]),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = argtypes, ctypes.c_int
    catalog = sdk.lib.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        reply = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert reply["ok"], reply
        identity, = (row for row in reply["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(catalog)
    data = Path(identity["directory"]).resolve()
    assert data.is_relative_to(root)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    principal = identity["id"].encode()
    source = dict(chat=TARGET, sequence=0, role="user", text=ORIGINAL)
    try:
        assert sdk.lib.dc_bind_identity(store, principal)
        for chat, title, messages in (
            (TARGET, "Owned delete fixture", [("user", ORIGINAL), ("assistant", NEIGHBOR)]),
            (SURVIVOR, "Owned retain fixture", [("user", RETAINED)]),
        ):
            archive = wire(dict(title=title, messages=[
                dict(role=role, content=content) for role, content in messages
            ]))
            assert sdk.lib.dc_transcript_restore(store, chat.encode(), principal, archive)
        assert sdk.lib.dc_index_pending(store, 16) == 0
        assert [line["text"] for line in sdk.get(store, "index.source", **source)] == [
            ORIGINAL, NEIGHBOR
        ]
    finally:
        sdk.lib.dc_close(store)
    # Force one reviewed chat to survive the bulk action, exercising partial
    # success and keeping the history workspace mounted throughout.
    with closing(sqlite3.connect(data / "conversations.sqlite")) as db, db:
        db.execute("CREATE TRIGGER fixture_keep_chat BEFORE DELETE ON chats "
                   "WHEN OLD.id='owned-retain' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    return sdk, data, source


def run(args, root, evidence):
    executable = args.app / "Contents/MacOS/Dunlin Copilot"
    library = executable.with_suffix(".debug.dylib")
    home, tmp, state = (root / name for name in ("home", "tmp", "data"))
    for directory in (home, tmp, state):
        directory.mkdir(mode=0o700)
    sandbox = root / "offline.sb"
    sandbox.write_text("(version 1)\n(allow default)\n(deny network*)\n")
    sdk, data, source = seed(library, state)
    print(f"app={args.app}\ndebug_dylib_sha256={sha256(library.read_bytes()).hexdigest()}", flush=True)

    def read(path, statement):
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True, timeout=2)) as db:
            return db.execute(statement).fetchall()

    def canonical():
        return dict(read(data / "conversations.sqlite", "SELECT id,state FROM chats"))

    before = canonical()
    assert set(before) == {TARGET, SURVIVOR}
    env = dict(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(tmp),
               PATH="/usr/bin:/bin:/usr/sbin:/sbin")
    with (evidence / "app.log").open("w") as log:
        proc = subprocess.Popen(
            ["/usr/bin/sandbox-exec", "-f", sandbox, executable, "--data-dir", state],
            env=env, stdout=log, stderr=log,
        )
        try:
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                assert proc.poll() is None, proc.returncode
                info = subprocess.run(
                    ["/usr/bin/lsappinfo", "info", "-only", "bundleID", str(proc.pid)],
                    capture_output=True, text=True, timeout=3,
                )
                if 'bundleID="org.dunlin.desktop"' in info.stdout:
                    break
                time.sleep(0.15)
            else:
                raise AssertionError("fixture PID did not register as the Dunlin app")

            def ax(*command):
                assert proc.poll() is None, proc.returncode
                return subprocess.check_output(
                    [args.ax, str(proc.pid), *command], text=True, timeout=8
                ).strip()

            def view(*present, absent=()):
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline:
                    tree = ax("dump")
                    (evidence / "last.ax").write_text(tree + "\n")
                    if all(marker in tree for marker in present) and all(
                        marker not in tree for marker in absent
                    ):
                        return tree
                    time.sleep(0.15)
                raise AssertionError((present, absent))

            def press(marker):
                view(marker)
                assert ax("press", marker) == "0", marker

            view("chat.search", "settings.open")
            ax("front")
            press("chat.search")
            view("search.input")
            assert ax("set", "search.input", QUERY) == "0"
            press("search.submit")
            press(f"search.source.{TARGET}:0")
            preview = ("命中的原话", ORIGINAL, NEIGHBOR, "search.open-chat")
            (evidence / "before.ax").write_text(view(*preview) + "\n")
            press("settings.open")
            press("权限与数据")
            press("data.deleteAll")
            press("取消")
            view(*preview, absent=("data.confirmDelete",))
            assert canonical() == before
            print("PASS cancellation preserved the mounted preview and both chat records", flush=True)
            cache = data / "history.sqlite"
            lock = closing(sqlite3.connect(cache, timeout=2)) if args.lock_index else nullcontext()
            with lock as connection:
                if connection is not None:
                    connection.execute("BEGIN IMMEDIATE")
                press("data.deleteAll")
                press("data.confirmDelete")
                view("已清理 1 个聊天", absent=("data.confirmDelete",))
                assert canonical() == {SURVIVOR: before[SURVIVOR]}
                if connection is not None:
                    assert read(cache, "SELECT chat FROM history_fts WHERE chat='owned-delete'")
                    assert read(data / "conversations.sqlite", "SELECT chat FROM index_deletions") == [
                        (TARGET,)
                    ]
                    print("PASS lock retained stale FTS entries and the durable cleanup intent")
                if args.expect_stale:
                    tree = view(*preview)
                    print("REPRO committed deletion left the original and adjacent text in the open preview")
                else:
                    tree = view("search.input", QUERY, f"search.source.{SURVIVOR}:0",
                                absent=(*preview, f"search.source.{TARGET}:0"))
                    assert any(
                        "search.input" in line and line.rstrip().endswith(QUERY)
                        for line in tree.splitlines()
                    ), "the submitted query should remain in the search field"
                    press(f"search.source.{SURVIVOR}:0")
                    view("命中的原话", RETAINED, "search.open-chat", absent=(ORIGINAL, NEIGHBOR))
                    print("PASS committed deletion withdrew the preview and retained the query and live hit")
                (evidence / "after-delete.ax").write_text(tree + "\n")
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=6)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=6)
            print(f"Fixture app PID {proc.pid} exited ({proc.returncode})", flush=True)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        reply = sdk.request(store, "index.source", **source)
        assert not reply["ok"] and reply["error"] == "source_changed", reply
    finally:
        sdk.lib.dc_close(store)
    print("PASS authoritative source lookup rejected the deleted chat")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("ax", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--expect-stale", action="store_true")
    parser.add_argument("--lock-index", action="store_true")
    args = parser.parse_args()
    args.app, args.ax = args.app.resolve(strict=True), args.ax.resolve(strict=True)
    evidence = args.evidence.resolve()
    evidence.mkdir(mode=0o700)
    (evidence / "OWNER").write_text("DEV-12 history deletion fixture and native evidence\n")
    with TemporaryDirectory(prefix="state.", dir=evidence) as scratch:
        run(args, Path(scratch), evidence)


if __name__ == "__main__":
    main()
