#!/usr/bin/env python3
"""macOS service and non-frontmost WorkspaceStore coverage for learned Skill uninstall."""
import http.server
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite as sqlite
from desktop_skill_draft_management import SDK, wire

MARKER = "Owned reviewed procedure DEV13"
PRIVATE = "PRIVATE_DRAFT_PROMPT"


class RecordingPeer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.server.last_request = self.rfile.read(int(self.headers["Content-Length"]))
        message = dict(role="assistant", content="PRIVATE_DRAFT_SOURCE")
        body = wire(dict(choices=[dict(index=0, finish_reason="stop", message=message)]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def prepare(sdk, db, work, server):
    def run(chat, prompt):
        config = wire(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",
                           model="owned", protocol="chat", stream=False, desktop_tools="noTools"))
        result = sdk.take(sdk.lib.dc_run(db, chat.encode(), config, prompt.encode(), None))
        assert result["status"] == "completed", result
        return server.last_request.decode()

    get = lambda op, **fields: sdk.get(db, op, **fields)

    def rows(scope="global", scope_id=""):
        return get("skills.list", scope=scope, scopeID=scope_id)

    get("projects.create", id="project", name="Owned project", path=str(work),
        instructions="", model="", policy="ask", context=[])
    for chat in (b"source", b"before", b"after"):
        assert sdk.lib.dc_add_chat(db, chat, chat, os.fsencode(work))
    run("source", PRIVATE)
    message = sdk.take(sdk.lib.dc_messages(db, b"source"))[-1]
    draft = get("skills.drafts.create", chat="source", sequence=message["sequence"],
                sourceHash=message["sourceHash"])
    draft = get("skills.drafts.update", id=draft["id"], revision=draft["revision"],
                title="Owned learned Skill", applicability="Owned scope", steps=[MARKER],
                checks=["Owned verification"], redactions=["Private note"])
    assert rows() == []
    approved = get("skills.drafts.approve", id=draft["id"], revision=draft["revision"])
    assert get("skills.drafts.approve", id=draft["id"], revision=draft["revision"]) == approved
    learned, = rows()
    assert learned["selected"]["digest"] == approved["digest"] and not learned["enabled"]
    local = work / "other-skill"
    local.mkdir()
    (local / "SKILL.md").write_text("---\nname: Other\ndescription: Independent Skill\nversion: 1.0.0\n---\nIndependent procedure DEV13\n")
    other = get("skills.import", path=str(local))
    for scope, scope_id in (("global", ""), ("project", "project"), ("chat", "before")):
        get("skills.bind", scope=scope, scopeID=scope_id, source=approved["source"],
            package=approved["package"], version=approved["version"], mode="enable")
    get("skills.bind", scope="global", scopeID="", source=other["source"],
        package=other["package"], version=other["version"], mode="enable")
    request = run("before", "Owned fresh request")
    assert MARKER in request and "Independent procedure DEV13" in request
    assert PRIVATE not in request and "Private note" not in request
    print("PASS completed turn, private editable draft, reviewed immutable version, explicit activation in model request",
          flush=True)
    return approved, other, draft, rows


def check(sdk, root, mode, executable):
    state, work = root / "state", root / "work"
    for directory in (state, work):
        directory.mkdir(mode=0o700)
    identity = sdk.lib.dc_identity_open(os.fsencode(state))
    assert identity
    isolated_directory = None
    try:
        if mode == "core":
            reply = sdk.take(sdk.lib.dc_identity_request(identity, wire(dict(
                op="create", id="isolated", name="Owned other identity", kind="person", members=[]))))
            assert reply["ok"], reply
            isolated_directory, = (Path(row["directory"]) for row in reply["data"] if row["id"] == "isolated")
        selected, = (row for row in sdk.take(sdk.lib.dc_identity_request(identity, b'{"op":"list"}'))["data"]
                     if row["selected"])
    finally:
        sdk.lib.dc_identity_close(identity)
    directory = Path(selected["directory"])
    db = sdk.lib.dc_open(os.fsencode(directory))
    assert db
    isolated_db = None
    with http.server.HTTPServer(("127.0.0.1", 0), RecordingPeer) as server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            if isolated_directory is not None:
                isolated_db = sdk.lib.dc_open(os.fsencode(isolated_directory))
                assert isolated_db
                isolated_work = root / "isolated-work"
                isolated_work.mkdir()
                isolated_skill, _, _, isolated_rows = prepare(sdk, isolated_db, isolated_work, server)
            installed, other, draft, rows = prepare(sdk, db, work, server)
            def uninstall(**changes):
                fields = dict(installed, scope="global", scopeID="")
                fields.update(changes)
                return sdk.request(db, "skills.uninstallLearned", **fields)
            if mode == "baseline":
                result = uninstall()
                print("BASELINE removal reply:", result, flush=True)
                assert result["ok"], result
                return
            if mode == "macos":
                sdk.lib.dc_close(db)
                db = None
                subprocess.run([executable, "--data-dir", str(state)], check=True, timeout=90)
                db = sdk.lib.dc_open(os.fsencode(directory))
                assert db
            else:
                assert uninstall(digest="0" * 64).get("error") == "skill_uninstall_changed"
                assert uninstall(version="not-reviewed").get("error") == "skill_uninstall_changed"
                assert uninstall(scope="chat", scopeID="before").get("error") == "invalid_skill_uninstall"
                assert uninstall(**other).get("error") == "invalid_skill_uninstall"
                sql = sqlite.connect(directory / "conversations.sqlite")
                try:
                    sql.execute("CREATE TRIGGER dev13_fail BEFORE DELETE ON skill_bindings "
                                "BEGIN SELECT RAISE(ABORT, 'owned fault'); END")
                    sql.commit()
                    assert uninstall().get("error") == "storage_error"
                    assert any(row["source"] == installed["source"] and row["enabled"] for row in rows())
                    sql.execute("DROP TRIGGER dev13_fail")
                    sql.commit()
                finally:
                    sql.close()
                assert uninstall()["ok"]
                assert uninstall().get("error") == "skill_uninstall_changed"
                print("PASS stale and non-learned requests rejected, injected fault rolled back, retry removed once")
            record = sdk.get(db, "skills.drafts.get", id=draft["id"])
            assert record["approved"] and record["version"] == installed["version"] and not record["installed"]
            repeat = sdk.request(db, "skills.drafts.approve", id=draft["id"], revision=draft["revision"])
            assert repeat.get("error") == "skill_draft_uninstalled"
            for stale_mode in ("enable", "disable", "inherit"):
                stale = sdk.request(db, "skills.bind", scope="global", scopeID="", mode=stale_mode, **installed)
                assert stale.get("error") == "version_missing_or_quarantined", stale
            sql = sqlite.connect(directory / "conversations.sqlite")
            try:
                assert sql.execute("SELECT count(*) FROM skill_bindings WHERE source = ?",
                                   (installed["source"],)).fetchone() == (0,)
            finally:
                sql.close()
            sdk.lib.dc_close(db)
            db = sdk.lib.dc_open(os.fsencode(directory))
            assert db
            for scope, scope_id in (("global", ""), ("project", "project"), ("chat", "before")):
                remaining = sdk.get(db, "skills.list", scope=scope, scopeID=scope_id)
                assert [row["source"] for row in remaining] == [other["source"]]
            config = wire(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",
                               model="owned", protocol="chat", stream=False, desktop_tools="noTools"))
            outcome = sdk.take(sdk.lib.dc_run(db, b"after", config, b"Owned after uninstall", None))
            assert outcome["status"] == "completed", outcome
            assert MARKER.encode() not in server.last_request
            assert b"Independent procedure DEV13" in server.last_request
            assert sdk.take(sdk.lib.dc_messages(db, b"source"))[-1]["content"] == "PRIVATE_DRAFT_SOURCE"
            print("PASS cold reopen, all scoped bindings removed, stale binds rejected, independent Skill and source history preserved")
            if isolated_db:
                assert any(row["source"] == isolated_skill["source"] and row["enabled"] for row in isolated_rows())
                print("PASS Skill in the other identity remains installed and enabled")
        finally:
            if isolated_db:
                sdk.lib.dc_close(isolated_db)
            if db:
                sdk.lib.dc_close(db)
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dunlin-learned-uninstall-") as tmp:
        check(SDK(sys.argv[1]), Path(tmp), sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
