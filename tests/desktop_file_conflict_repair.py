"""Owned same-run CSS mismatch with mocked model and independent new approval."""
from contextlib import closing
import ctypes as C
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import time
import sys
import threading

from desktop_skill_draft_management import SDK, wire

stage = Path(sys.argv[1]).resolve()
phase, case = sys.argv[2:]
assert phase in {"before", "after"} and case in {"fresh", "stale", "identical", "decline", "native", "external", "cold"}
assert (stage / "OWNER").read_text().startswith("Owner Codex macOS project file conflict automatic repair;")
sdk = SDK(str(stage / phase / "libdunlin-test.dylib"))
lib = sdk.lib
work, data = [stage / (prefix + "-" + phase + "-" + case) for prefix in ("work", "data")]
data.mkdir(mode=0o700)
(work / "public").mkdir(parents=True)
relative = "public/style.css"
target = work / relative
before = "/* 颜色 */\r\nbody { color: black; }\r\n"
first = before.replace("black", "green")
final = first + "button { margin: 4px; }\r\n"
external = first + "/* separate local editor */\r\n"
if case == "external":
    final = external + "button { margin: 4px; }\r\n"
target.write_bytes(before.encode())
prompt = "Update the text color and then add button spacing."
P, S = C.c_void_p, C.c_char_p
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Event = C.CFUNCTYPE(None, P, S, S)
Cancelled = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancelled)]


def sha(value):
    return hashlib.sha256(value.encode()).hexdigest()


def call(id, name, **args):
    return dict(id=id, type="function", function=dict(name=name, arguments=json.dumps(args, ensure_ascii=False)))


approvals, requests, errors, checked_noop = [], [], [], []


@Approve
def approve(_, name, arguments):
    payload = json.loads(arguments)
    assert name == b"write_file" and payload["path"] == relative
    approvals.append(payload)
    if len(approvals) == 2:
        if case == "external":
            target.write_bytes(external.encode())
        elif case == "identical":
            stat = target.stat()
            checked_noop.append((stat.st_ino, stat.st_mtime_ns))
    return int(case != "decline" or len(approvals) != 3)


hooks = Hooks(None, Event(), approve, Cancelled())


def replies(request):
    messages = request["messages"]
    requests.append(messages)
    n = len(requests)
    receipts = {m["tool_call_id"]: m["content"] for m in messages if m["role"] == "tool"}
    assert [m["content"] for m in messages if m["role"] == "user"] == [prompt]
    if n == 1:
        return [
            call("edit-1", "write_file", path=relative, text=first, expected_sha256=sha(before)),
            call("old-hash", "write_file", path=relative,
                 text=first if case == "identical" else final, expected_sha256=sha(before)),
        ]
    if n == 2:
        assert json.loads(receipts["edit-1"])["sha256"] == sha(first)
        conflict = json.loads(receipts["old-hash"])
        assert target.read_bytes() == (external if case == "external" else first).encode()
        if case == "identical":
            assert conflict["status"] == "unchanged" and conflict["effectApplied"] is False
            assert conflict["sha256"] == sha(first)
            return []
        assert conflict["error"] == "file_version_conflict"
        assert conflict["path"] == relative and conflict["effectApplied"] is False
        assert conflict["reason"] == "digest_mismatch" and "read_file" in conflict["message"]
        return [call("read-current", "read_file", path=relative)]
    if n == 3:
        read = json.loads(receipts["read-current"])
        current = external if case == "external" else first
        assert read["text"] == current and read["sha256"] == sha(current)
        return [call("repair", "write_file", path=relative, text=final,
                     expected_sha256=sha(before) if case in {"stale", "cold"} else read["sha256"])]
    if case == "stale" and n in {4, 5}:
        assert json.loads(receipts["repair" if n == 4 else "repair-2"])["effectApplied"] is False
        return [call("repair-2" if n == 4 else "repair-3", "write_file", path=relative,
                     text=final, expected_sha256=sha(before))]
    if case == "cold":
        if n == 4:
            assert all(json.loads(receipts[key])["effectApplied"] is False for key in ("old-hash", "repair"))
            return [call("cold-read", "read_file", path=relative)]
        if n == 5:
            read = json.loads(receipts["cold-read"])
            assert read["text"] == first and read["sha256"] == sha(first)
            return [call("cold-edit", "write_file", path=relative, text=final, expected_sha256=read["sha256"])]
        assert n == 6 and json.loads(receipts["cold-edit"])["sha256"] == sha(final)
        return []
    assert n == 4 and case in {"fresh", "native", "external"}
    assert json.loads(receipts["repair"])["sha256"] == sha(final)
    return []


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            query = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            tools = replies(query)
            message = dict(role="assistant", content=None, tool_calls=tools) if tools else dict(
                role="assistant", content="OWNED_CSS_SETTLED")
            row = dict(index=0, message=message, finish_reason="tool_calls" if tools else "stop")
            result = wire(dict(choices=[row]))
            mime = "application/json"
            if query.get("stream"):
                for index, item in enumerate(tools):
                    item["index"] = index
                stream_row = dict(index=0, delta=message, finish_reason=row["finish_reason"])
                result = b"data: " + wire(dict(choices=[stream_row])) + b"\n\ndata: [DONE]\n\n"
                mime = "text/event-stream"
            code = 200
        except Exception as e:
            errors.append(repr(e))
            result = wire({"error": {"message": "Owned test assertion"}})
            code, mime = 400, "application/json"
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(result)))
        self.end_headers()
        self.wfile.write(result)


def native_check(peer):
    store = lib.dc_open(os.fsencode(data))
    assert store and lib.dc_add_chat(store, b"chat", b"Owned CSS", os.fsencode(work))
    try:
        model = dict(id="owned-css", name="Owned CSS model", model="fixture", protocolName="chat",
                     maxOutput=512, authentication="none", endpoint=f"http://127.0.0.1:{peer.server_port}/v1")
        sdk.get(store, "config.save", revision=0, models=[model], providers=[])
        sdk.get(store, "chats.update", id="chat", field="model", value="owned-css")
    finally:
        lib.dc_close(store)
    app = stage / "xcode/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS/Dunlin Copilot"
    sandbox = stage / "loopback.sb"
    with (stage / "native-app.log").open("ab") as log:
        app_process = subprocess.Popen(["/usr/bin/sandbox-exec", "-f", sandbox, app, "--data-dir", data],
                                       stdout=log, stderr=log)
    def ax(*args):
        assert app_process.poll() is None
        return subprocess.check_output([stage / "ax", str(app_process.pid), *args], text=True, timeout=8)

    def wait(check, label):
        expires = time.monotonic() + 22
        while time.monotonic() < expires:
            try:
                value = check()
                if value:
                    return value
            except subprocess.CalledProcessError:
                pass
            time.sleep(.15)
        raise AssertionError(label)

    def visible(*labels):
        def match():
            snapshot = ax("dump")
            return snapshot if all(label in snapshot for label in labels) else None
        return wait(match, labels)

    def press(label):
        visible(label)
        assert ax("press", label).strip() == "0"
    try:
        press("chat.row.chat")
        visible("chat.send", "输入消息")
        assert ax("set", "输入消息", prompt).strip() == "0"
        press("chat.send")
        with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
            last = 0
            def next_grant():
                return db.execute("SELECT id,args FROM grant_records WHERE chat=? AND id>? AND status='awaiting' "
                                  "ORDER BY id DESC LIMIT 1", ("chat", last)).fetchone()
            for text, expected, previous_bytes in [(first, sha(before), before), (final, sha(before), first),
                                                    (final, sha(first), first)]:
                last, args = wait(next_grant, "fresh native fixture approval")
                assert json.loads(args) == {"path": relative, "text": text, "expected_sha256": expected}
                assert target.read_bytes() == previous_bytes.encode()
                visible("approval.allowOnce", relative)
                press("approval.allowOnce")
            visible("OWNED_CSS_SETTLED")
            assert db.execute("SELECT status FROM run_records").fetchall() == [("completed",)]
    finally:
        if app_process.poll() is None:
            app_process.terminate()
            try:
                app_process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                app_process.kill()
                app_process.wait(timeout=6)
    assert target.read_bytes() == final.encode() and not errors and len(requests) == 4
    print("PASS actual Debug chat reached independent fresh approval and completed the original CSS turn", flush=True)


with ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer:
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    try:
        if case == "native":
            native_check(peer)
            sys.exit(0)
        store = lib.dc_open(os.fsencode(data))
        assert store and lib.dc_add_chat(store, b"chat", b"Owned CSS", os.fsencode(work))
        profile = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1",
                       model="fixture", protocol="chat", stream=False, desktop_tools="ask")
        try:
            result = sdk.take(lib.dc_run(store, b"chat", wire(profile), prompt.encode(), C.byref(hooks)))
            print("Observed", result["status"], "requests", len(requests), "approvals", len(approvals), flush=True)
            assert not errors, errors
            rows = sdk.get(store, "receipts.list", chat="chat")["items"]
            assert all(row["state"] == "applied" for row in rows), rows
            expected = 2 if phase == "after" and case in {"fresh", "external", "cold"} else 1
            assert len(rows) == expected
            expected_bytes = final if expected == 2 else external if case == "external" else first
            assert target.read_bytes() == expected_bytes.encode()
            if phase == "before":
                assert result["status"] == "failed" and result.get("retryRun") and len(requests) == 1
                print("BASELINE stale hash stopped the whole turn before a read", flush=True)
                sys.exit(1)
            if case in {"fresh", "identical", "external", "cold"}:
                assert result["status"] == "completed" and result["text"] == "OWNED_CSS_SETTLED"
                assert len(requests) == (6 if case == "cold" else 2 if case == "identical" else 4)
            else:
                assert result["status"] == ("denied" if case == "decline" else "failed") and len(requests) == (5 if case == "stale" else 3)
            expected_hashes = [sha(before), sha(before)]
            if case != "identical":
                expected_hashes.append(sha(before) if case in {"stale", "cold"} else sha(external) if case == "external" else sha(first))
            if case == "stale":
                expected_hashes += [sha(before), sha(before)]
            if case == "cold":
                expected_hashes.append(sha(first))
            assert [p["expected_sha256"] for p in approvals] == expected_hashes
            if case == "identical":
                stat = target.stat()
                assert checked_noop == [(stat.st_ino, stat.st_mtime_ns)]
        finally:
            lib.dc_close(store)
        if case in {"stale", "cold"}:
            store = lib.dc_open(os.fsencode(data))
            assert store
            try:
                outcomes = sdk.get(store, "chat.outcomes", chat="chat")
                if case == "stale":
                    outcome = outcomes[-1]
                    assert outcome["continuationKind"] == "file_version_conflict" and outcome["retryRun"], outcome
                    assert "3 consecutive times" in outcome["detail"] and len(requests) == 5
                else:
                    # This case now recovers in its original turn. Cold-open
                    # the settled result and prove an old run cannot replay it.
                    assert not outcomes, outcomes  # Completed replies need no terminal card.
                    with closing(sqlite3.connect((data/"conversations.sqlite").as_uri()+"?mode=ro", uri=True)) as db:
                        completed_run, = db.execute("SELECT id FROM run_records").fetchone()
                        state = json.loads(db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])
                        assert state["status"] == 0 and not state["active"] and not state.get("pending"), state
                    lib.dc_retry_chat_turn.argtypes, lib.dc_retry_chat_turn.restype = [P, S, S, S, P, S], P
                    stale_retry = sdk.take(lib.dc_retry_chat_turn(store, b"chat", wire(profile),
                        completed_run.encode(), C.byref(hooks), b""))
                    assert stale_retry["status"] == "busy" and len(requests) == 6
                    assert target.read_bytes() == final.encode()
                    assert len(sdk.get(store, "receipts.list", chat="chat")["items"]) == 2
            finally:
                lib.dc_close(store)
        with closing(sqlite3.connect((data/"conversations.sqlite").as_uri()+"?mode=ro", uri=True)) as db:
            committed = db.execute("SELECT count(*) FROM run_records").fetchone()
            assert committed == (1,), committed
        print("PASS", case, "exact workspace bytes, no duplicate user input or unauthorized effect", flush=True)
    finally:
        peer.shutdown()
