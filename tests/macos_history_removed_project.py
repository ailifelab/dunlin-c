"""Exercise project removal while the native history page has a submitted scope."""
from contextlib import closing
import ctypes as C
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


QUERY = "ArchiveScopeFixture"
TARGET = "owned-first"
OTHER = "owned-other"
TARGET_HIT = f"search.source.{TARGET}-chat:0"
OTHER_HIT = f"search.source.{OTHER}-chat:0"


def seed(sdk, root):
    identities = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert identities
    try:
        identity, = (row for row in sdk.take(sdk.lib.dc_identity_request(
            identities, b'{"op":"list"}'))["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(identities)
    data = Path(identity["directory"]).resolve()
    assert data.is_relative_to(root / "data")
    for name, args, result in (
        ("dc_bind_identity", [C.c_void_p, C.c_char_p], C.c_int),
        ("dc_transcript_restore", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p], C.c_int),
        ("dc_index_pending", [C.c_void_p, C.c_uint], C.c_int),
        ("dc_search_filtered", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_int64], C.c_void_p),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = args, result

    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        assert sdk.lib.dc_bind_identity(store, identity["id"].encode())
        sdk.get(store, "config.save", revision=0, providers=[], models=[
            dict(id="fixture", name="Owned local", model="owned", endpoint="http://127.0.0.1:1/v1",
                 authentication="none", protocolName="chat", maxOutput=256)])
        for project, title in ((TARGET, "Owned First"), (OTHER, "Owned Other")):
            workspace = root / project
            workspace.mkdir()
            (workspace / "preserve.txt").write_text(title)
            sdk.get(store, "projects.create", id=project, name=title, path=str(workspace), model="fixture",
                    policy="noTools", instructions="", context=[])
            chat = project + "-chat"
            archive = wire(dict(title=title + " chat", messages=[dict(role="user", content=QUERY + " " + title)]))
            assert sdk.lib.dc_transcript_restore(store, chat.encode(), identity["id"].encode(), archive)
            sdk.get(store, "chats.update", id=chat, field="project", value=project)
        assert sdk.lib.dc_index_pending(store, 8) == 0
    finally:
        sdk.lib.dc_close(store)
    return data


def check_ui(driver, evidence, database, baseline, root, context_menu=None):
    def wait(find, label, timeout=15):
        until = time.monotonic() + timeout
        tree = "No accessibility tree was returned."
        while time.monotonic() < until:
            try:
                tree = driver("dump")
            except subprocess.CalledProcessError as error:
                tree = f"Accessibility driver exit {error.returncode}: {error.output or ''}"
                continue
            if find(tree):
                return tree
            time.sleep(.15)
        (evidence / "last.ax").write_text(tree + "\n")
        raise AssertionError(label)

    def show(*markers, absent=()):
        return wait(lambda tree: all(key in tree for key in markers)
                    and all(key not in tree for key in absent), (markers, absent))

    def press(key):
        show(key)
        assert driver("press", key) == "0", key

    def choose(key, label):
        press(key)
        def options(tree):
            return [row.split()[0] for row in tree.splitlines()
                    if " AXMenuItem " in row and row.strip().endswith(label)]
        menu = wait(options, label)
        item, = options(menu)
        assert driver("press", "#" + item) == "0", label

    def query(statement):
        with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
            return db.execute(statement).fetchall()

    def projects():
        return {row[0] for row in query("SELECT id FROM projects")}

    def removal(project, confirm, right_click=False):
        if right_click:
            show("project.home." + project)
            try:
                assert driver(context_menu, "project.home." + project) == "0"
            except subprocess.TimeoutExpired:
                pass  # Showing a native contextual menu can keep AX action tracking open.
        else:
            press("project.list")
            press("projects.settings." + project)
        show("移除项目…")
        try:
            driver("press", "移除项目…")
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            pass  # AppKit may keep the accessibility action open while the alert is modal.
        if baseline:
            show("保留聊天并移除", "归档聊天并移除")
            press("保留聊天并移除" if confirm == "project.remove.confirm" else "取消")
            show(absent=("归档聊天并移除",))
        else:
            observed = show("project.remove.confirm", "project.remove.cancel", str(root / project), "文件内容会保留")
            if right_click:
                (evidence / "right-click-confirm.ax").write_text(observed + "\n")
            press(confirm)
            show(absent=("project.remove.confirm",))

    original = query("SELECT id,state FROM chats ORDER BY id")
    press("chat.search")
    choose("search.project", "Owned First")
    assert driver("set", "search.input", QUERY) == "0"
    press("search.submit")
    show(TARGET_HIT, absent=(OTHER_HIT,))
    removal(TARGET, "project.remove.cancel", right_click=context_menu)
    assert projects() == {TARGET, OTHER}
    press("chat.search")
    show(TARGET_HIT, absent=(OTHER_HIT,))
    print("PASS cancellation keeps scoped search and its hit", flush=True)

    with closing(sqlite3.connect(database, timeout=2)) as db, db:
        db.execute("CREATE TRIGGER fixture_remove_rollback BEFORE DELETE ON projects "
                   "WHEN OLD.id='owned-first' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    try:
        removal(TARGET, "project.remove.confirm")
        show("storage_error")
        assert projects() == {TARGET, OTHER}
        press("chat.search")
        show(TARGET_HIT, absent=(OTHER_HIT,))
        print("PASS failed removal keeps scoped search and its hit", flush=True)
    finally:
        with closing(sqlite3.connect(database, timeout=2)) as db, db:
            db.execute("DROP TRIGGER fixture_remove_rollback")

    removal(OTHER, "project.remove.confirm")
    show(absent=("project.settings." + OTHER,))
    assert projects() == {TARGET}
    press("chat.search")
    show(TARGET_HIT, absent=(OTHER_HIT,))
    print("PASS removing an unrelated project keeps the selected search scope", flush=True)

    removal(TARGET, "project.remove.confirm")
    assert not projects()
    assert query("SELECT id,state FROM chats ORDER BY id") == (original if baseline else [])
    assert all((root / p / "preserve.txt").is_file() for p in (TARGET, OTHER))
    press("chat.search")
    if baseline:
        tree = show(TARGET_HIT, absent=(OTHER_HIT,))
        (evidence / "stale.ax").write_text(tree)
        print("REPRO the deleted project still has its cached history hit", flush=True)
        return
    tree = show("所有项目", QUERY, "search.submit", absent=(TARGET_HIT, OTHER_HIT))
    assert any("search.input" in row and row.strip().endswith(QUERY) for row in tree.splitlines())
    (evidence / "reset.ax").write_text(tree)
    press("search.submit")
    show(absent=(TARGET_HIT, OTHER_HIT))
    print("PASS removal clears the deleted project filter and search cache, and keeps the on-disk files", flush=True)


def main():
    app, ax, evidence = [Path(arg).resolve() for arg in sys.argv[1:4]]
    baseline = "--baseline" in sys.argv[4:]
    context_menu = "right" if "--context-menu" in sys.argv[4:] else (
        "show-menu" if "--accessible-menu" in sys.argv[4:] else None)
    assert any(part.startswith("history-project-removal.") for part in app.parts)
    evidence.mkdir()
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(executable.with_name("Dunlin Copilot.debug.dylib"))
    with TemporaryDirectory(prefix="history-removal-", dir=evidence.parent) as temporary:
        root = Path(temporary)
        for name in ("data", "home", "tmp"):
            (root / name).mkdir(mode=0o700)
        data = seed(sdk, root)
        with open_app(executable, ax, root, evidence) as driver:
            check_ui(driver, evidence, data / "conversations.sqlite", baseline, root, context_menu)
        store = sdk.lib.dc_open(os.fsencode(data))
        assert store
        try:
            source = dict(chat=TARGET + "-chat", sequence=0, text=QUERY + " Owned First", role="user")
            assert sdk.take(sdk.lib.dc_search_filtered(store, QUERY.encode(), TARGET.encode(), 0)) == []
            old = sdk.request(store, "index.source", project=TARGET, **source)
            assert not old["ok"] and old["error"] == "source_changed"
            if baseline:
                assert sdk.get(store, "index.source", **source)[0]["text"] == source["text"]
            else:
                assert not sdk.request(store, "index.source", **source)["ok"]
        finally:
            sdk.lib.dc_close(store)
        print("PASS the C store removes the project chat and its search source", flush=True)
    if baseline:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
