"""Exercise literal read-only listing from an ordinary native macOS chat."""

from contextlib import closing, contextmanager
import http.server
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys
import threading

from macos_trajectory_usage import SDK, wait


CHAT = "owned-bound-literal-listing"
MODEL = "owned-listing-fixture"
PUBLIC = "ordinary file.txt"
HIDDEN = ".ordinary-note"
SECRET = ".Env.fixture"
LINK = "outside-link.txt"
CONTENTS = {PUBLIC: b"owned list sample\n", HIDDEN: b"normal hidden note\n", SECRET: b"SECRET_FIXTURE\n"}
CASES = {
    "Control literal listing": ("shell", {"command": "ls -la"}),
    "Clustered literal listing": ("shell", {"command": "ls -lah"}),
    "Exact executable literal listing": ("exec", {"executable": "/bin/ls", "argv": ["-lah"]}),
}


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
            tool, args = CASES[name]
            identifier = f"list-{list(CASES).index(name)}"
            if rows[-1]["role"] == "tool":
                assert rows[-1]["tool_call_id"] == identifier
                delta = {"role": "assistant", "content": "Observed receipt for " + name}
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
            frame = dict(choices=[dict(index=0, delta=delta, finish_reason=reason)])
            wire = b"data: " + json.dumps(frame).encode() + b"\n\ndata: [DONE]\n\n"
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
            id="owned-model", name="Owned listing model", model=MODEL,
            endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat", authentication="none",
            maxOutput=128,
        )])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned ordinary listing", os.fsencode(workspace))
        sdk.get(store, "chats.update", id=CHAT, field="model", value="owned-model")
    finally:
        sdk.lib.dc_close(store)


@contextmanager
def native(app, opener, driver, stage, data):
    exe = app / "Contents/MacOS/Dunlin Copilot"
    pid = int(subprocess.check_output([opener, app, data, stage / "home", stage / "tmp"], text=True, timeout=20))

    def owned():
        process = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], capture_output=True, text=True)
        return process.stdout.strip() == str(exe)

    def ax(*arguments):
        assert owned()
        return subprocess.check_output([driver, str(pid), *arguments], text=True, timeout=10).strip()

    try:
        wait(owned, "owned original application")
        ax("activate")
        yield ax
    finally:
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "owned app exited")


def receipt_state(data, work):
    with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        bound, project = db.execute(
            "SELECT c.workspace,p.project FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?",
            (CHAT,),
        ).fetchone()
        assert bound == str(work) and not project, (bound, project)
        assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        db.row_factory = sqlite3.Row
        return [dict(row) for row in db.execute(
            "SELECT name,call_id,stage,outcome,result,grant_id FROM tool_records WHERE chat=? ORDER BY id", (CHAT,)
        )]


def exercise(stage, app, opener, driver, sdk, peer):
    data, work, outside = (stage / name for name in ("data", "workspace", "outside.txt"))
    for directory in (stage / "home", stage / "tmp", data, work):
        directory.mkdir(mode=0o700)
    for name, content in CONTENTS.items():
        (work / name).write_bytes(content)
    outside.write_bytes(b"OUTSIDE_FIXTURE\n")
    (work / LINK).symlink_to(outside)
    seed(sdk, data, work, peer.server_port)

    def observe(ax, name, predicate):
        def probe():
            view = ax("dump").split(" AXMenuBar ", 1)[0]
            assert "允许执行这条命令" not in view and "操作授权" not in view, "unexpected approval panel"
            assert not peer.errors, peer.errors
            return view if predicate(view) else None
        view = wait(probe, name)
        (stage / f"{name}.ax").write_text(view + "\n")

    with native(app, opener, driver, stage, data) as ax:
        observe(ax, "sidebar", lambda view: f"chat.row.{CHAT}" in view)
        assert ax("press", f"chat.row.{CHAT}") == "0"
        observe(ax, "composer", lambda view: "chat.send" in view)
        for index, (name, (tool, _)) in enumerate(CASES.items()):
            assert ax("set", "输入消息", name) == "0"
            assert ax("press", "chat.send") == "0"

            def settled(view):
                rows = receipt_state(data, work)
                return len(rows) == index + 1 and rows[-1]["outcome"] and "chat.stop" not in view

            observe(ax, f"case-{index}", settled)
            row = receipt_state(data, work)[-1]
            print(name, row, flush=True)
            assert (row["name"], row["call_id"], row["grant_id"]) == (tool, f"list-{index}", None), row
    rows = receipt_state(data, work)
    assert len(rows) == len(CASES) and not peer.errors
    assert [row["case"] for row in peer.wire if row["phase"] == "proposal"] == list(CASES)
    for row in rows:
        assert not any(secret in row["result"] for secret in (SECRET, LINK, "SECRET_FIXTURE", "OUTSIDE_FIXTURE"))
    assert {path.name for path in work.iterdir()} == {*CONTENTS, LINK}
    assert all((work / name).read_bytes() == content for name, content in CONTENTS.items())
    assert (work / LINK).is_symlink() and (work / LINK).readlink() == outside
    assert outside.read_bytes() == b"OUTSIDE_FIXTURE\n"
    (stage / "observations.json").write_text(json.dumps(dict(receipts=rows, wire=peer.wire, grants=0), indent=2) + "\n")
    control = json.loads(rows[0]["result"])
    assert {entry["name"] for entry in control} == {PUBLIC, HIDDEN}, control
    for row in rows:
        assert row["outcome"] == "completed", row
        assert json.loads(row["result"]) == control, row
    print("PASS literal shell and exact exec listing match the scoped control without approvals or effects", flush=True)


def main():
    stage, app, opener, driver, sdk = [Path(value).resolve() for value in sys.argv[1:]]
    stage.mkdir(mode=0o700)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.wire, peer.errors = [], []
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            exercise(stage, app, opener, driver, sdk, peer)
        finally:
            peer.shutdown()


if __name__ == "__main__":
    main()
