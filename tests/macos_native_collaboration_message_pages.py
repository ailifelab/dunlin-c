"""Drive the real collaboration message pager through macOS Accessibility."""

import argparse
import ctypes as C
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory
import time

from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


COUNTS = {"partial": 103, "exact": 100}
OLDER = "更早的协作消息"


def seed(sdk, root):
    identities = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert identities
    try:
        selected, = (row for row in sdk.take(sdk.lib.dc_identity_request(
            identities, b'{"op":"list"}'))["data"] if row["selected"])
        identity = Path(selected["directory"]).resolve()
        assert identity.is_relative_to(root / "data")
    finally:
        sdk.lib.dc_identity_close(identities)

    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        config = sdk.get(store, "config.save", revision=0, providers=[], models=[
            dict(id="fixture", name="Owned model", model="owned", endpoint="http://127.0.0.1:1/v1",
                 authentication="none", protocolName="chat", maxOutput=256)])
        for project, count in COUNTS.items():
            workspace = root / project
            workspace.mkdir()
            sdk.get(store, "projects.create", id=project, name=f"Owned {project.title()}",
                    path=str(workspace), model="fixture", policy="noTools", instructions="", context=[])
            for member in ("sender", "receiver"):
                sdk.get(store, "agents.create", id=f"{project}-{member}", project=project, model="fixture",
                        task=f"Owned {project} {member}", revision=config["revision"])
            for index in range(1, count + 1):
                marker = f"fixture-{project}-{index:03d}"
                sdk.get(store, "agents.send", project=project, sender=f"agent-{project}-sender",
                        receiver=f"agent-{project}-receiver", id=marker, text=marker, target="next-turn")
    finally:
        sdk.lib.dc_close(store)
    return identity


def read_messages(sdk, identity):
    read = sdk.lib.dc_read_view
    read.argtypes = [C.c_char_p, C.c_char_p]
    read.restype = C.c_void_p
    snapshot = {}
    for project in COUNTS:
        rows = []
        before = 0
        while True:
            result = sdk.take(read(os.fsencode(identity), wire(dict(op="agents.messages", project=project, before=before))))
            assert result["ok"], result
            page = result["data"]
            rows.extend(page)
            if len(page) < 100:
                break
            before = page[-1]["id"]
        snapshot[project] = rows
    return snapshot


def check_view(driver, evidence):
    def snapshot(predicate, name):
        deadline = time.monotonic() + 12
        tree = ""
        while time.monotonic() < deadline:
            tree = driver("dump")
            if predicate(tree):
                (evidence / f"{name}.ax").write_text(tree + "\n")
                return tree
            time.sleep(.15)
        (evidence / f"{name}.ax").write_text(tree + "\n")
        raise AssertionError(f"Missing expected AX state: {name}")

    def press(label):
        assert driver("press", label) == "0", label

    def markers(tree, project):
        return re.findall(rf"\bfixture-{project}-(\d{{3}})\b", tree)

    def rows(high, low):
        return [f"{i:03d}" for i in range(high, low - 1, -1)]

    def select_project(previous, title):
        assert driver("project", previous) == "0"
        assert driver("choose", title) == "0"

    snapshot(lambda tree: "agents.open" in tree, "sidebar")
    press("agents.open")
    snapshot(lambda tree: "普通聊天" in tree, "ordinary")
    select_project("普通聊天", "Owned Partial")
    snapshot(lambda tree: markers(tree, "partial") == rows(103, 4) and OLDER in tree, "partial-first")
    press(OLDER)
    final = snapshot(lambda tree: markers(tree, "partial") == rows(103, 1), "partial-final")
    assert OLDER not in final, "older action still visible after the final three messages"
    print("PASS native partial final page shows all 103 messages once and hides the older action", flush=True)

    press("刷新")
    snapshot(lambda tree: markers(tree, "partial") == rows(103, 4) and OLDER in tree, "refreshed")
    print("PASS native refresh restores the first page and its older action", flush=True)
    select_project("Owned Partial", "Owned Exact")
    snapshot(lambda tree: markers(tree, "exact") == rows(100, 1) and not markers(tree, "partial")
             and OLDER in tree, "exact-first")
    press(OLDER)
    snapshot(lambda tree: markers(tree, "exact") == rows(100, 1) and not markers(tree, "partial")
             and OLDER not in tree, "exact-final")
    print("PASS project switch isolates rows and the empty boundary probe hides the older action", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("ax", type=Path)
    parser.add_argument("evidence", type=Path)
    args = parser.parse_args()
    app, ax, evidence = (p.resolve() for p in (args.app, args.ax, args.evidence))
    assert any(part.startswith("collab-message-pages.") for part in app.parts)
    assert app.as_posix().endswith("/xcode/Build/Products/Debug/Dunlin Copilot.app")
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", app], check=True)
    evidence.mkdir()
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(executable.with_name("Dunlin Copilot.debug.dylib"))
    with TemporaryDirectory(prefix="collab-state-", dir=evidence.parent) as temporary:
        root = Path(temporary).resolve()
        for name in ("data", "home", "tmp"):
            (root / name).mkdir(mode=0o700)
        identity = seed(sdk, root)
        before = read_messages(sdk, identity)
        assert {project: len(rows) for project, rows in before.items()} == COUNTS
        try:
            with open_app(executable, ax, root, evidence) as driver:
                check_view(driver, evidence)
        finally:
            assert read_messages(sdk, identity) == before
            print("PASS native pagination leaves all 203 persisted messages unchanged", flush=True)


if __name__ == "__main__":
    main()
