#!/usr/bin/env python3
"""Cold same-turn continuation for a rejected batch of bare executable names."""
import argparse
from contextlib import closing
import sqlite3
import ctypes as C
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import traceback

from desktop_interrupted_correction import Hooks, Event, Approval, Cancel, call, model_reply
from desktop_skill_draft_management import SDK, wire

CHAT = b"node-check"
PROMPT = "Update the fixture, inspect the files and then validate the JavaScript."
ANSWER = "已检查文件内容。命令环境未配置，JavaScript 语法验证仍待执行。"
COMMAND_PATHS = ("public/a.js", "public/b.js", "public/photo-viewer.js")
WRITE = {"path": "summary.txt", "text": "owned write once\n", "expected_sha256": "new"}
READS = {path: f"const value = {i};\n" for i, path in enumerate(
    [*COMMAND_PATHS, *(f"note-{i}.txt" for i in range(21))])}


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        server = self.server
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = payload["messages"]
            server.requests.append(payload)
            step = len(server.requests)
            if step == 1:
                body = model_reply([call("first-write", "write_file", WRITE)])
            elif step in (2, 3):
                first = 12 * (step - 2)
                body = model_reply([call(f"read-{i}", "read_file", {"path": path})
                                    for i, path in enumerate(list(READS)[first:first+12], first)])
            elif step == 4:
                body = model_reply([call(f"invalid-{i}", "exec", {"executable": "node", "argv": ["--check", path]})
                                    for i, path in enumerate(COMMAND_PATHS)])
            elif step in (5, 6):
                assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
                prefix = [(m["tool_call_id"], m["content"]) for m in messages if m["role"] == "tool"]
                assert prefix[:28] == server.prefix
                names = {entry["function"]["name"] for entry in payload.get("tools", [])}
                assert {"read_file", "list_files"} <= names, names
                if step == 5:
                    body = model_reply([call("validation-read", "read_file", {"path": COMMAND_PATHS[-1]})])
                else:
                    assert prefix[28][0] == "validation-read" and len(prefix) == 29
                    body = model_reply(text=ANSWER)
            else:
                raise AssertionError("unexpected provider request")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            server.errors.append(traceback.format_exc())
            self.send_error(400)


def open_sdk(library):
    sdk = SDK(library)
    P, S = C.c_void_p, C.c_char_p
    for name in ("dc_run_with_secret", "dc_retry_chat_turn"):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = [P, S, S, S, P, S], P
    return sdk


def observe(approvals, starts, seed=False):
    @Event
    def event(_, name, raw):
        if name == b"tool.start":
            starts.append(raw.decode())

    @Approval
    def approve(_, name, raw):
        proposal = (name.decode(), json.loads(raw))
        approvals.append(proposal)
        return int(seed and approvals == [("write_file", WRITE)])

    return Hooks(None, event, approve, Cancel())


def seed_checkpoint(library, root, config):
    sdk = open_sdk(library)
    lib = sdk.lib
    approvals, starts = [], []
    hooks = observe(approvals, starts, seed=True)
    store = lib.dc_open(os.fsencode(root / "state"))
    assert store
    try:
        assert lib.dc_add_chat(store, CHAT, b"Owned Node case", os.fsencode(root / "work"))
        failed = sdk.take(lib.dc_run_with_secret(store, CHAT, config, PROMPT.encode(), C.byref(hooks), b""))
        assert len(starts) == 25 and approvals == [("write_file", WRITE)], (starts, approvals)
        return failed
    finally:
        lib.dc_close(store)


def drive(library, root, seed_library):
    sdk = open_sdk(library)
    lib = sdk.lib
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    (work / "public").mkdir(parents=True)
    for path, content in READS.items():
        (work / path).write_text(content)
    target = work / WRITE["path"]
    approvals, starts = [], []
    hooks = observe(approvals, starts)
    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.requests, peer.errors = [], []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="chat", model="fixture",
                           desktop_auth="none", desktop_tools="ask", max_rounds=8, stream=False))
        try:
            if seed_library:
                output = subprocess.check_output(
                    [sys.executable, "-Bu", __file__, seed_library, "--seed-worker", str(root), config.decode()],
                    text=True, timeout=20)
                failed = json.loads(output)
            else:
                failed = seed_checkpoint(library, root, config)
            store = lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert not peer.errors and len(peer.requests) == 4, peer.errors
                assert failed["status"] == "failed" and failed.get("retryRun"), failed
                assert "exec.executable must be an absolute path" in failed["text"], failed
                assert target.read_text() == WRITE["text"]
                before_file = (target.stat().st_ino, target.stat().st_mtime_ns, sha256(target.read_bytes()).hexdigest())
                before = sdk.take(lib.dc_messages(store, CHAT))
                with closing(sqlite3.connect((state / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
                    [(raw,)] = db.execute("SELECT state FROM chats WHERE id=?", (CHAT.decode(),)).fetchall()
                canonical = json.loads(raw)["messages"]
                peer.prefix = [(m["tool_call_id"], m["content"]) for m in canonical if m["role"] == "tool"]
                assert len(peer.prefix) == 28
                assert [m["content"] for m in before if m["role"] == "user"] == [PROMPT]
                outcome = sdk.get(store, "chat.outcomes", chat=CHAT.decode())[-1]
                assert "25 次工具结果，其中 0 次失败" in outcome["text"] and "3 次未执行" in outcome["text"], outcome
            finally:
                lib.dc_close(store)

            with closing(sqlite3.connect(state/"conversations.sqlite")) as db:
                [record] = db.execute("SELECT id,result FROM tool_records WHERE call_id='first-write'").fetchall()
                with db:
                    db.execute("UPDATE tool_records SET result=result||char(32) WHERE id=?", (record[0],))
            store = lib.dc_open(os.fsencode(state))
            assert store
            try:
                damaged = sdk.get(store, "chat.outcomes", chat=CHAT.decode())[-1]
                assert damaged.get("retryBlocked")=="tool_receipts" and not damaged.get("retryRun"), damaged
                retry = sdk.take(lib.dc_retry_chat_turn(store, CHAT, config, failed["retryRun"].encode(),
                                                     C.byref(hooks), b""))
                assert retry["status"]=="busy" and len(peer.requests)==4 and not approvals and not starts, retry
            finally:
                lib.dc_close(store)
            with closing(sqlite3.connect(state/"conversations.sqlite")) as db, db:
                db.execute("UPDATE tool_records SET result=? WHERE id=?", (record[1],record[0]))
            print("PASS legacy recovery rejected mismatched receipt before any new model request or approval.")
            store = lib.dc_open(os.fsencode(state))
            assert store
            try:
                same = sdk.get(store, "chat.outcomes", chat=CHAT.decode())[-1]
                assert same["retryRun"] == outcome["retryRun"] == failed["retryRun"], (same, outcome)
                assert "绝对路径" in same["text"] and same["detail"] == failed["text"], same
                token = same["retryRun"].encode()
                result = sdk.take(lib.dc_retry_chat_turn(store, CHAT, config, token, C.byref(hooks), b""))
                assert not peer.errors and len(peer.requests) == 6, peer.errors
                assert (result["status"], result["text"]) == ("completed", ANSWER), result
                messages = sdk.take(lib.dc_messages(store, CHAT))
                assert messages[:len(before)] == before
                assert starts == ["validation-read"] and not approvals
                assert (target.stat().st_ino, target.stat().st_mtime_ns, sha256(target.read_bytes()).hexdigest()) == before_file
                stale = sdk.take(lib.dc_retry_chat_turn(store, CHAT, config, token, C.byref(hooks), b""))
                assert stale["status"] == "busy" and len(peer.requests) == 6, stale
                print("PASS cold same-turn continuation kept 25 settled results and 3 skip receipts, "
                      "preserved the single write, and left unavailable Node syntax validation pending.", flush=True)
            finally:
                lib.dc_close(store)
        finally:
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda value: str(Path(value).resolve(strict=True)))
    parser.add_argument("--seed-library", type=lambda value: str(Path(value).resolve(strict=True)),
                        help="historical dylib used only to create the failed checkpoint in a separate process")
    parser.add_argument("--seed-worker", nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    assert sys.platform == "darwin"
    if args.seed_worker:
        root, config = args.seed_worker
        print(json.dumps(seed_checkpoint(args.library, Path(root), config.encode())))
    else:
        with tempfile.TemporaryDirectory(prefix="dunlin-exec-path-") as temporary:
            drive(args.library, Path(temporary), args.seed_library)
