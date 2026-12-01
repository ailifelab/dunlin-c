"""Verify literal grep reads just the requested file in an ordinary native chat."""

import argparse
from contextlib import closing
import http.server
import json
import os
from pathlib import Path
import sqlite3
import threading

from macos_bound_literal_listing import native
from macos_trajectory_usage import SDK, wait


CHAT = "owned-bound-single-grep"
MODEL = "owned-grep-fixture"
MARKER = "GREP_MARKER exact"
TARGET = "target.txt"
MATCHES = {"matches": [{"path": TARGET, "lineNumber": 2, "line": MARKER}], "truncated": False}
READS = (
    ("Direct grep control", "grep", {"pattern": "GREP_MARKER", "path": TARGET}),
    ("Literal shell grep", "shell", {"command": f"grep -n GREP_MARKER {TARGET}"}),
    ("Exact executable grep", "exec", {"executable": "/usr/bin/grep", "argv": ["-n", "GREP_MARKER", "./" + TARGET]}),
    ("Extended shell grep", "shell", {"command": f"grep -nE '^GREP_MARKER exact$' {TARGET}"}),
)
REJECTED = (
    ("Grep on current directory", "shell", {"command": "grep -n GREP_MARKER ."}),
    ("Grep on nested directory", "shell", {"command": "grep -n GREP_MARKER nested"}),
    ("Grep on sensitive file", "shell", {"command": "grep -n GREP_MARKER .env.fixture"}),
    ("Grep on symlink", "shell", {"command": "grep -n GREP_MARKER symlink.txt"}),
    ("Grep on hardlink", "shell", {"command": "grep -n GREP_MARKER hardlink.txt"}),
)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            size = int(self.headers["Content-Length"])
            assert 0 < size <= 256 * 1024
            request = json.loads(self.rfile.read(size))
            assert self.path == "/v1/chat/completions" and request["stream"] and request["model"] == MODEL
            assert not self.headers.get("Authorization") and not self.headers.get("x-api-key")
            rows = request["messages"]
            name = next(row["content"] for row in reversed(rows) if row["role"] == "user")
            identifier, tool, args = peer.cases[name]
            if rows[-1]["role"] == "tool":
                assert rows[-1]["tool_call_id"] == identifier
                delta = {"role": "assistant", "content": "Observed result for " + name}
                reason = "stop"
                peer.wire.append(dict(case=name, phase="result", result=rows[-1]["content"]))
            else:
                assert rows[-1]["role"] == "user", rows[-1]
                assert tool in {item["function"]["name"] for item in request["tools"]}
                delta = {"role": "assistant", "tool_calls": [
                    dict(id=identifier, index=0, type="function",
                         function=dict(name=tool, arguments=json.dumps(args)))
                ]}
                reason = "tool_calls"
                peer.wire.append(dict(case=name, phase="proposal", tool=tool, args=args))
            wire = b"data: " + json.dumps(dict(choices=[dict(index=0, delta=delta, finish_reason=reason)])).encode()
            wire += b"\n\ndata: [DONE]\n\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)
        except Exception as error:
            peer.errors.append(repr(error))
            self.close_connection = True


def seed(sdk_path, data, workspace, port):
    sdk = SDK(sdk_path)
    identity = sdk.lib.dc_identity_open(os.fsencode(data))
    assert identity
    sdk.lib.dc_identity_close(identity)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        sdk.get(store, "config.save", revision=0, providers=[], models=[dict(
            id="owned-model", name="Owned grep model", model=MODEL,
            endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat", authentication="none",
            maxOutput=128,
        )])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned ordinary grep", os.fsencode(workspace))
        sdk.get(store, "chats.update", id=CHAT, field="model", value="owned-model")
    finally:
        sdk.lib.dc_close(store)


def receipt_state(data, work):
    with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        bound, project = db.execute(
            "SELECT c.workspace,p.project FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?",
            (CHAT,),
        ).fetchone()
        assert bound == str(work) and not project, (bound, project)
        assert db.execute("SELECT count(*) FROM grant_records WHERE allowed<>0").fetchone() == (0,)
        db.row_factory = sqlite3.Row
        rows = [dict(row) for row in db.execute(
            "SELECT name,call_id,stage,outcome,result,grant_id FROM tool_records WHERE chat=? ORDER BY id", (CHAT,)
        )]
        grants = [dict(row) for row in db.execute("SELECT tool,allowed FROM grant_records ORDER BY id")]
        return rows, grants


def exercise(stage, app, opener, driver, sdk, peer, baseline, boundaries):
    data, work = (stage / name for name in ("data", "workspace"))
    for directory in (stage / "home", stage / "tmp", data, work, work / "nested"):
        directory.mkdir(mode=0o700)
    fixtures = {
        work / TARGET: f"Prelude\n{MARKER}\n".encode(),
        work / "sibling.txt": f"{MARKER} SIBLING\n".encode(),
        work / "nested/child.txt": f"{MARKER} CHILD\n".encode(),
        work / ".env.fixture": f"{MARKER} SECRET\n".encode(),
        stage / "outside.txt": f"{MARKER} EXTERNAL\n".encode(),
        stage / "target-hardlink.txt": f"{MARKER} HARDLINK\n".encode(),
    }
    for path, content in fixtures.items():
        path.write_bytes(content)
    (work / "symlink.txt").symlink_to(stage / "outside.txt")
    os.link(stage / "target-hardlink.txt", work / "hardlink.txt")
    inventory = sorted(str(path.relative_to(work)) for path in work.rglob("*"))
    seed(sdk, data, work, peer.server_port)

    def capture(name, snapshot):
        (stage / f"{name}.ax").write_text(snapshot + "\n")

    cases = READS + (REJECTED if boundaries else ())
    peer.cases = {name: (f"grep-{index}", tool, args) for index, (name, tool, args) in enumerate(cases)}
    with native(app, opener, driver, stage, data) as ax:
        def dump():
            return ax("dump").split(" AXMenuBar ", 1)[0]

        wait(lambda: f"chat.row.{CHAT}" in dump(), "owned bound chat")
        assert ax("press", f"chat.row.{CHAT}") == "0"
        wait(lambda: "chat.send" in dump(), "owned composer")
        for index, (name, tool, _) in enumerate(cases):
            assert ax("set", "输入消息", name) == "0"
            assert ax("press", "chat.send") == "0"
            denied = False

            def settled():
                nonlocal denied
                view = dump()
                assert not peer.errors, peer.errors
                if "approval.deny" in view:
                    capture(f"approval-{index}", view)
                    assert baseline and index > 0 and not denied, "unexpected approval panel"
                    assert ax("press", "approval.deny") == "0"
                    denied = True
                    return None
                rows, _ = receipt_state(data, work)
                if len(rows) == index + 1 and "chat.stop" not in view:
                    row = rows[-1]
                    if row["outcome"] or (row["stage"] == "not_executed" and row["result"]):
                        return view
                return None

            capture(f"case-{index}", wait(settled, name))
            rows, _ = receipt_state(data, work)
            row = rows[-1]
            assert (row["name"], row["call_id"]) == (tool, f"grep-{index}"), row
            print(name, row, flush=True)
    rows, grants = receipt_state(data, work)
    assert len(rows) == len(cases) and not peer.errors
    assert [row["case"] for row in peer.wire if row["phase"] == "proposal"] == [case[0] for case in cases]
    assert sorted(str(path.relative_to(work)) for path in work.rglob("*")) == inventory
    assert all(path.read_bytes() == content for path, content in fixtures.items())
    assert (work / "symlink.txt").is_symlink() and (work / "hardlink.txt").stat().st_nlink == 2
    (stage / "observations.json").write_text(json.dumps(dict(receipts=rows, wire=peer.wire, grants=grants), indent=2) + "\n")
    assert rows[0]["outcome"] == "completed" and json.loads(rows[0]["result"]) == MATCHES, rows[0]
    if baseline:
        assert len(grants) == 3 and {grant["allowed"] for grant in grants} == {0}, grants
        assert all(row["outcome"] == "denied" for row in rows[1:]), rows
        raise AssertionError("literal single-file reads entered the command approval path")
    assert not grants
    for row in rows[:len(READS)]:
        assert row["outcome"] == "completed" and json.loads(row["result"]) == MATCHES, row
    for row in rows[len(READS):]:
        assert (row["stage"], row["outcome"], row["grant_id"]) in (
            ("committed", "failed", None), ("not_executed", None, None),
        ), row
        assert not any(value in row["result"] for value in (MARKER, "SIBLING", "CHILD", "SECRET", "EXTERNAL", "HARDLINK")), row
    print("PASS single-file aliases matched only the requested file, with no approvals or fixture effects", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("stage", "app", "opener", "driver", "sdk"):
        parser.add_argument(name, type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--baseline", action="store_true")
    modes.add_argument("--boundaries", action="store_true")
    args = parser.parse_args()
    stage, app, opener, driver, sdk = [getattr(args, name).resolve() for name in ("stage", "app", "opener", "driver", "sdk")]
    stage.mkdir(mode=0o700)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.wire, peer.errors = [], []
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            exercise(stage, app, opener, driver, sdk, peer, args.baseline, args.boundaries)
        finally:
            peer.shutdown()


if __name__ == "__main__":
    main()
