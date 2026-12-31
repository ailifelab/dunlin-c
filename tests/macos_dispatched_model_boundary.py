#!/usr/bin/env python3
"""Compare cold open and explicit continuation after an interrupted model dispatch."""
import argparse
from contextlib import closing
import ctypes as C
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import traceback

from desktop_interrupted_correction import Approval, Cancel, Event, Hooks, call, file_stamp
from desktop_skill_draft_management import SDK, wire

CHAT = b"model-dispatch"
PROMPT = "Write the owned marker once and report its status."
PARTIAL = "Partial text from an interrupted request"
ANSWER = "The owned marker is present."
WRITE = {"path": "owned.txt", "text": "one owned effect\n", "expected_sha256": "new"}


def checkpoint(root):
    uri = (root / "state/conversations.sqlite").as_uri()
    with closing(sqlite3.connect(uri + "?mode=ro", uri=True)) as conn:
        [(raw,)] = conn.execute("SELECT state FROM chats WHERE id=?", (CHAT.decode(),)).fetchall()
        state = json.loads(raw)
        records = conn.execute("SELECT call_id,stage,result FROM tool_records WHERE chat=? ORDER BY id",
                               (CHAT.decode(),)).fetchall()
        (status,) = conn.execute("SELECT status FROM run_records WHERE id=?",
                                 (state["_dunlin_run"],)).fetchone()
    return state, records, status


def chunk(delta, reason=None):
    return b"data: " + wire({"choices": [{"index": 0, "delta": delta, "finish_reason": reason}]}) + b"\n\n"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        fixture = self.server
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            payload = json.loads(raw)
            assert payload.get("stream")
            messages = payload["messages"]
            assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT]
            assert PARTIAL not in raw.decode()
            fixture.requests.append(raw)
            step = len(fixture.requests)
            if step == 1:
                proposal = call("write-once", "write_file", WRITE)
                proposal["index"] = 0
                body = chunk({"role": "assistant", "tool_calls": [proposal]}, "tool_calls")
            elif step in (2, 3):
                results = [m for m in messages if m["role"] == "tool"]
                assert len(results) == 1 and results[0]["tool_call_id"] == "write-once"
                assert json.loads(results[0]["content"])["sha256"] == sha256(WRITE["text"].encode()).hexdigest()
                if step == 2:
                    body = chunk({"role": "assistant", "content": PARTIAL})
                else:
                    assert raw == fixture.requests[1]
                    body = chunk({"role": "assistant", "content": ANSWER}, "stop")
            else:
                raise AssertionError(f"unexpected model request {step}")

            if step != 2:
                body += b"data: [DONE]\n\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body) + (2048 if step == 2 else 0)))
            self.end_headers()
            self.wfile.write(body)
            self.wfile.flush()
            if step == 2:
                assert fixture.release.wait(12), "did not release the interrupted request"
        except Exception:
            fixture.errors.append(traceback.format_exc())
            try:
                self.send_error(400)
            except OSError:
                pass


def worker(library, root, mode, rounds, port):
    sdk = SDK(library)
    lib = sdk.lib
    P, S = C.c_void_p, C.c_char_p
    lib.dc_run_with_secret.argtypes, lib.dc_run_with_secret.restype = [P, S, S, S, P, S], P
    profile = wire(dict(base_url=f"http://127.0.0.1:{port}/v1", protocol="chat",
                        model="fixture", desktop_auth="none", desktop_tools="ask",
                        desktop_file_profile="dsh-rc3",
                        max_rounds=int(rounds), timeout_ms=10000, stream=True))
    starting = mode in ("start", "native-start")
    target = root / "work/owned.txt"
    grants, starts = [], []

    @Approval
    def approve(_, name, raw):
        proposal = (name.decode(), json.loads(raw))
        grants.append(proposal)
        return int(starting and grants == [("write_file", WRITE)] and not target.exists())

    @Event
    def event(_, kind, raw):
        if kind == b"tool.start":
            starts.append(raw.decode())
        if starting and kind == b"delta" and PARTIAL in raw.decode():
            (root / "partial-observed").touch()

    hooks = Hooks(None, event, approve, Cancel())
    store = lib.dc_open(os.fsencode(root / "state"))
    assert store
    try:
        if starting:
            assert lib.dc_add_chat(store, CHAT, b"Owned dispatch", os.fsencode(root / "work"))
        if mode == "native-start":
            native = dict(id="owned", name="Owned model", model="fixture", protocolName="chat",
                          authentication="none", endpoint=f"http://127.0.0.1:{port}/v1", maxOutput=512)
            sdk.get(store, "config.save", revision=0, models=[native], providers=[])
            sdk.get(store, "chats.update", id=CHAT.decode(), field="model", value="owned")
        result = None
        if mode != "inspect":
            result = sdk.take(lib.dc_run_with_secret(store, CHAT, profile,
                PROMPT.encode() if starting else None, C.byref(hooks), b""))
        outcomes = sdk.get(store, "chat.outcomes", chat=CHAT.decode())
        print(json.dumps(dict(result=result, outcomes=outcomes, grants=grants, starts=starts)))
    finally:
        lib.dc_close(store)


def scenario(library, root, rounds, expect_inline):
    (root / "work").mkdir(parents=True)
    (root / "state").mkdir(mode=0o700)
    target = root / "work/owned.txt"
    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.errors, peer.requests, peer.release = [], [], threading.Event()
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()

        def command(mode):
            return [sys.executable, "-Bu", __file__, library, "--worker", str(root), mode,
                    str(rounds), str(peer.server_port)]

        def invoke(mode):
            result = subprocess.run(command(mode), text=True, capture_output=True, timeout=18, check=True)
            view = json.loads(result.stdout)
            assert not peer.errors and not view["grants"] and not view["starts"], view
            return view

        try:
            with subprocess.Popen(command("start"), stdout=subprocess.PIPE, stderr=subprocess.PIPE) as first:
                try:
                    until = time.monotonic() + 12
                    while not (root / "partial-observed").exists() and first.poll() is None:
                        if time.monotonic() >= until:
                            break
                        time.sleep(.03)
                    assert (root / "partial-observed").exists(), (first.poll(), peer.errors, len(peer.requests))
                    sdk = SDK(library)
                    reader = sdk.lib.dc_read_view
                    reader.argtypes = [C.c_char_p, C.c_char_p]
                    reader.restype = C.c_void_p
                    live = sdk.take(reader(os.fsencode(root / "state"),
                        wire(dict(op="chat.outcomes", chat=CHAT.decode()))))
                    assert live == {"ok": True, "data": []}, live
                finally:
                    if first.poll() is None:
                        first.kill()
                    peer.release.set()
                assert first.wait(timeout=5) == -signal.SIGKILL
            before, receipts, run_status = checkpoint(root)
            assert len(peer.requests) == before["rounds"] == 2 and before["active"] and not before.get("pending")
            assert PARTIAL not in json.dumps(before)
            assert run_status == "running"
            assert [(call_id, stage) for call_id, stage, _ in receipts] == [("write-once", "committed")]
            stamp = file_stamp(target)
            assert stamp[0] == WRITE["text"].encode()
            inspected = invoke("inspect")
            assert inspected["result"] is None, inspected
            if expect_inline:
                [outcome] = inspected["outcomes"]
                assert "模型请求" in outcome["text"], outcome
                if rounds == 3:
                    assert outcome["resumeRun"] == before["_dunlin_run"], outcome
                else:
                    assert "额度已用完" in outcome["text"] and not outcome.get("resumeRun"), outcome
            else:
                assert not inspected["outcomes"], inspected
            assert checkpoint(root) == (before, receipts, run_status)
            assert len(peer.requests) == 2 and file_stamp(target) == stamp

            if expect_inline and rounds == 3:
                sqlite = root / "state/conversations.sqlite"
                with closing(sqlite3.connect(sqlite)) as db, db:
                    db.execute("UPDATE desktop_model_requests SET through=through+1")
                assert not invoke("inspect")["outcomes"]
                with closing(sqlite3.connect(sqlite)) as db, db:
                    db.execute("UPDATE desktop_model_requests SET through=through-1")
                    db.execute("UPDATE tool_records SET result=result||char(32) WHERE call_id='write-once'")
                [blocked] = invoke("inspect")["outcomes"]
                assert blocked.get("retryBlocked") == "tool_receipts" and not blocked.get("resumeRun"), blocked
                refusal = invoke("resume")
                assert refusal["result"]["status"] == "busy" and len(peer.requests) == 2, refusal
                with closing(sqlite3.connect(sqlite)) as db, db:
                    db.execute("UPDATE tool_records SET result=? WHERE call_id='write-once'", (receipts[0][2],))
                assert checkpoint(root) == (before, receipts, run_status)
                print("PASS live or stale boundary hides continuation; damaged receipts block the UI and direct resume.")

            resumed = invoke("resume")
            after, same_receipts, final_status = checkpoint(root)
            assert not after["active"] and same_receipts == receipts and file_stamp(target) == stamp
            assert after["_dunlin_run"] == before["_dunlin_run"]
            assert after["messages"][:len(before["messages"])] == before["messages"]
            assert PARTIAL not in json.dumps(after)
            if rounds == 2:
                assert final_status == resumed["result"]["status"] == "budget"
                assert after["rounds"] == len(peer.requests) == 2
                print("PASS cold open issued no request; explicit resume at the round cap issued none.")
            else:
                assert final_status == resumed["result"]["status"] == "completed"
                assert resumed["result"]["text"] == ANSWER
                assert after["rounds"] == len(peer.requests) == 3
                assert after["messages"][-1]["content"] == ANSWER
                print("PASS cold open issued no request; explicit resume repeated only the model request "
                      "with identical wire bytes, prior file effect intact and partial stream discarded.")
        finally:
            peer.release.set()
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda text: str(Path(text).resolve(strict=True)))
    parser.add_argument("--expect-inline", action="store_true")
    parser.add_argument("--worker", nargs=4, help=argparse.SUPPRESS)
    args = parser.parse_args()
    assert sys.platform == "darwin"
    if args.worker:
        root, mode, rounds, port = args.worker
        worker(args.library, Path(root), mode, rounds, port)
    else:
        with tempfile.TemporaryDirectory(prefix="dunlin-dispatched-model-") as scratch:
            for maximum in (3, 2):
                scenario(args.library, Path(scratch) / str(maximum), maximum, args.expect_inline)
