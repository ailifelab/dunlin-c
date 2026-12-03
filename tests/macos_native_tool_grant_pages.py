"""Read exactly full and partially final grant pages in the real chat sheet."""
from contextlib import closing
import hashlib
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_skill_draft_management import SDK
from macos_native_skill_version_intent import open_app


def seed(sdk, root):
    identities = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert identities
    try:
        identity, = (Path(row["directory"]).resolve() for row in
                     sdk.take(sdk.lib.dc_identity_request(identities, b'{"op":"list"}'))["data"]
                     if row["selected"])
        assert identity.is_relative_to(root / "data")
    finally:
        sdk.lib.dc_identity_close(identities)

    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        sdk.get(store, "config.save", revision=0, providers=[], models=[
            dict(id="fixture", name="Owned model", model="owned", endpoint="http://127.0.0.1:1/v1",
                 authentication="none", protocolName="chat", maxOutput=256)])
        for chat in ("exact", "partial"):
            assert sdk.lib.dc_add_chat(store, chat.encode(), ("Owned grants " + chat).encode(), b"")
    finally:
        sdk.lib.dc_close(store)

    database = identity / "conversations.sqlite"
    digest = hashlib.sha256(b"{}").hexdigest()
    with closing(sqlite3.connect(database)) as db:
        for chat, count in (("exact", 200), ("partial", 201)):
            db.executemany(
                "INSERT INTO grant_records(chat,tool,args,args_hash,allowed,status,started,decided,ended) "
                "VALUES(?,?,'{}',?,1,'expired',100,102,103)",
                [(chat, "fixture-" + chat + "-" + str(i), digest) for i in range(1, count + 1)],
            )
        db.commit()
    return database


def saved_grants(database):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        return db.execute("SELECT * FROM grant_records ORDER BY id").fetchall()


def check_sheet(driver, evidence):
    older = "加载更早的记录"

    def snapshot(*markers, absent=(), tool=None, timeout=18):
        deadline = time.monotonic() + timeout
        tree = ""
        while time.monotonic() < deadline:
            try:
                tree = driver("dump")
            except subprocess.CalledProcessError:
                continue
            if (all(marker in tree for marker in markers) and all(marker not in tree for marker in absent)
                    and (tool is None or tool.search(tree))):
                return tree
            time.sleep(.15)
        (evidence / "last.ax").write_text(tree + "\n")
        raise AssertionError((markers, absent, tool))

    def press(label):
        assert driver("press", label) == "0", label

    for chat, other, newest in (("partial", "exact", 201), ("exact", "partial", 200)):
        oldest = re.compile(rf"\bfixture-{chat}-1\b")
        snapshot(f"chat.row.{chat}")
        press(f"chat.row.{chat}")
        snapshot("grants.open")
        press("grants.open")
        first = snapshot(f"fixture-{chat}-{newest}", older, absent=(f"fixture-{other}-",))
        print(f"{chat}: first page contains newest and a load-older action", flush=True)
        if chat == "partial":
            assert not oldest.search(first)
        press(older)
        last = snapshot(absent=(older, f"fixture-{other}-"), tool=oldest, timeout=10)
        assert len(oldest.findall(last)) == 1
        print(f"PASS {chat}: final page retains its oldest item once and clears its cursor", flush=True)
        press("完成")


def main():
    app, ax, evidence = [Path(arg).resolve() for arg in sys.argv[1:]]
    evidence.mkdir()
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(executable.with_name("Dunlin Copilot.debug.dylib"))
    with TemporaryDirectory(prefix="tool-grant-pages-", dir=evidence.parent) as temporary:
        root = Path(temporary)
        for name in ("data", "home", "tmp"):
            (root / name).mkdir(mode=0o700)
        database = seed(sdk, root)
        before = saved_grants(database)
        assert len(before) == 401
        try:
            with open_app(executable, ax, root, evidence) as driver:
                check_sheet(driver, evidence)
        finally:
            assert saved_grants(database) == before
            print("PASS displaying and paging both chats changed no persisted authorization", flush=True)


if __name__ == "__main__":
    main()
