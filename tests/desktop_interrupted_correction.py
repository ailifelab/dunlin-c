#!/usr/bin/env python3
"""Recover same-turn CSS tool work using the production macOS Desktop C host."""
import argparse
from contextlib import closing
import ctypes as C
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import traceback

from desktop_skill_draft_management import SDK, wire


CHAT = b"css"
PATH = "public/style.css"
BEFORE = "/* 颜色 */\r\nbody { color: black; }\r\n"
FIRST = BEFORE.replace("black", "green")
FINAL = FIRST + "button { margin: 4px; }\r\n"
EXTERNAL = FIRST + "/* external edit after interruption */\r\n"
PRIOR = "Keep the stylesheet in CRLF."
PRIOR_REPLY = "I will preserve CRLF."
PROMPT = "Change the text color, then add button spacing."
ANSWER = "CSS correction completed."
CONSUMED = "tool correction interrupted; retry already consumed"
SAVED_SIBLING_CASES = ("saved-sibling", "saved-sibling-external", "saved-sibling-no-history")
P, S = C.c_void_p, C.c_char_p
Event = C.CFUNCTYPE(None, P, S, S)
Approval = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approval), ("cancelled", Cancel)]


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def write_args(text, base):
    return dict(path=PATH, text=text, expected_sha256=sha(base))


def call(id, name, args):
    return dict(id=id, type="function", function=dict(name=name, arguments=json.dumps(args)))


def model_reply(calls=(), text=None):
    message = dict(role="assistant", content=text)
    if calls:
        message["tool_calls"] = calls
    return wire(dict(choices=[dict(index=0, message=message, finish_reason="tool_calls" if calls else "stop")]))


def worker(library, root, port, mode, token=""):
    sdk = SDK(library)
    lib = sdk.lib
    lib.dc_run_with_secret.argtypes, lib.dc_run_with_secret.restype = [P, S, S, S, P, S], P
    lib.dc_retry_chat_turn.argtypes, lib.dc_retry_chat_turn.restype = [P, S, S, S, P, S], P
    profile = wire(dict(base_url=f"http://127.0.0.1:{port}/v1", protocol="chat", model="fixture",
                        desktop_auth="none", desktop_tools="ask",
                        max_rounds=2 if root.name == "budget" else 5, timeout_ms=4000,
                        stream=False))
    work, target = root / "work", root / "work" / PATH
    expected = {
        "start": [(write_args(FIRST, BEFORE), BEFORE), (write_args(FINAL, BEFORE), FIRST)],
        "retry": [(write_args(FINAL, FIRST), FIRST)],
    }.get(mode, [])
    if root.name == "crash" and mode == "resume":
        expected = [(write_args(FINAL, FIRST), FIRST)]
    if root.name in SAVED_SIBLING_CASES and mode == "resume":
        current = EXTERNAL if root.name == "saved-sibling-external" else FIRST
        expected = [(write_args(FINAL, BEFORE), current)]
        if root.name == "saved-sibling":
            expected.append((write_args(FINAL, FIRST), FIRST))
    approvals, starts, errors = [], [], []

    @Approval
    def approve(_, name, raw):
        args = json.loads(raw)
        index = len(approvals)
        approvals.append(args)
        if name != b"write_file" or index >= len(expected):
            errors.append("unexpected approval")
            return 0
        proposal, current = expected[index]
        if args != proposal or target.read_bytes() != current.encode():
            errors.append("approval did not precede the exact proposed write")
            return 0
        if mode == "resume" and index == 0:
            if any(row.get("resumeRun") for row in read_outcomes(library, root)):
                errors.append("a live resumed batch still exposed its cold Continue action")
                return 0
        return 1

    @Event
    def event(_, name, raw):
        if name == b"tool.start":
            starts.append(raw.decode())
        boundary = (b"tool.finalized" if root.name in SAVED_SIBLING_CASES else
                    b"tool.post_execute" if root.name == "saved-pending-effect" else None)
        if boundary and mode == "start" and name == boundary and raw == b"first-write":
            # Hold the live owner at the exact checkpoint the parent will
            # inspect again after killing this isolated worker.
            (root / "boundary").touch()
            sys.stdin.buffer.read(1)
            os.kill(os.getpid(), signal.SIGKILL)

    hooks = Hooks(None, event, approve, Cancel())
    store = lib.dc_open(os.fsencode(root / "state"))
    assert store
    try:
        if mode == "start":
            assert lib.dc_add_chat(store, CHAT, b"CSS fixture", os.fsencode(work))
            prior = sdk.take(lib.dc_run_with_secret(store, CHAT, profile, PRIOR.encode(), C.byref(hooks), b""))
            assert prior["status"] == "completed", prior
            result = sdk.take(lib.dc_run_with_secret(store, CHAT, profile, PROMPT.encode(), C.byref(hooks), b""))
        elif mode == "resume":
            result = sdk.take(lib.dc_run_with_secret(store, CHAT, profile, None, C.byref(hooks), b""))
        elif mode in {"retry", "stale"}:
            result = sdk.take(lib.dc_retry_chat_turn(store, CHAT, profile, token.encode(), C.byref(hooks), b""))
        else:
            assert mode == "inspect"
            result = None
        assert not errors, errors
        report = dict(result=result, approvals=approvals, starts=starts,
                      messages=sdk.take(lib.dc_messages(store, CHAT)),
                      receipts=sdk.get(store, "receipts.list", chat=CHAT.decode())["items"],
                      outcomes=sdk.get(store, "chat.outcomes", chat=CHAT.decode()))
        if mode == "inspect" and (root.name in SAVED_SIBLING_CASES or root.name == "saved-pending-effect"):
            lib.dc_chats.argtypes, lib.dc_chats.restype = [P], P
            report["chats"] = sdk.take(lib.dc_chats(store))
            report["recovery"] = sdk.request(store, "recovery.inspect", chat=CHAT.decode())
        print(json.dumps(report))
    finally:
        lib.dc_close(store)


def read_sql(root, statement):
    db = root / "state" / "conversations.sqlite"
    with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as conn:
        return conn.execute(statement).fetchall()


def checkpoint(root):
    [(state,)] = read_sql(root, "SELECT state FROM chats WHERE id='css'")
    return json.loads(state)


def file_stamp(target):
    stat = target.stat()
    return target.read_bytes(), stat.st_ino, stat.st_mtime_ns


def check_prefix(messages, receipts=None):
    assert [m["content"] for m in messages if m["role"] == "user"] == [PRIOR, PROMPT]
    assert any(m["role"] == "assistant" and m["content"] == PRIOR_REPLY for m in messages)
    calls = [c["id"] for m in messages for c in m.get("tool_calls", [])]
    tools = {m["tool_call_id"]: m["content"] for m in messages if m["role"] == "tool"}
    assert calls == list(tools) and calls[:2] == ["first-write", "stale-write"], (calls, tools)
    assert json.loads(tools["first-write"])["sha256"] == sha(FIRST), tools
    conflict = json.loads(tools["stale-write"])
    assert conflict["error"] == "file_version_conflict" and conflict["reason"] == "digest_mismatch", tools
    assert conflict["path"] == PATH and conflict["effectApplied"] is False, tools
    if receipts is not None:
        assert [tools[key] for key in calls[:2]] == receipts
    return tools


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        fixture = self.server
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert not request.get("stream"), request
            messages = request["messages"]
            fixture.requests.append(messages)
            step = len(fixture.requests)
            body = self.reply(step, messages)
            if body is None:
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            fixture.errors.append(traceback.format_exc())
            self.send_error(400)

    def reply(self, step, messages):
        fixture = self.server
        target = fixture.root / "work" / PATH
        if step == 1:
            assert messages[-1]["content"] == PRIOR
            return model_reply(text=PRIOR_REPLY)
        if step == 2:
            assert messages[-1]["content"] == PROMPT
            return model_reply([call("first-write", "write_file", write_args(FIRST, BEFORE)),
                                call("stale-write", "write_file", write_args(FINAL, BEFORE))])

        tools = check_prefix(messages, fixture.receipts)
        if fixture.scenario in SAVED_SIBLING_CASES:
            assert fixture.scenario == "saved-sibling", "guard case dispatched a correction request"
            step += 1  # This case resumes the open batch before any correction request.
        if step == 3:
            saved = checkpoint(fixture.root)
            assert saved["active"] and not saved.get("pending"), saved
            assert saved["repair"]["phase"] == "used" and saved["repair"]["kind"] == "observation" and saved["repair"]["id"] == "stale-write", saved
            fixture.receipts = [tools["first-write"], tools["stale-write"]]
            fixture.interrupted_file = file_stamp(target)
            assert fixture.interrupted_file[0] == FIRST.encode()
            if fixture.scenario == "crash":
                # The parent sends SIGKILL while this handler still owns the unanswered request.
                fixture.sent.set()
                assert fixture.release.wait(15), "parent did not finish crash injection"
                return None
            # Send a real truncated response after the correction request is durable.
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", "200")
            self.end_headers()
            self.wfile.write(b'{"choices":[')
            self.wfile.flush()
            self.connection.shutdown(socket.SHUT_WR)
            fixture.sent.set()
            return None
        if step == 4:
            assert list(tools) == ["first-write", "stale-write"]
            assert file_stamp(target) == fixture.interrupted_file
            return model_reply([call("retry-read", "read_file", dict(path=PATH))])
        if step == 5:
            read = json.loads(tools["retry-read"])
            assert read["text"] == FIRST and read["sha256"] == sha(FIRST), read
            assert file_stamp(target) == fixture.interrupted_file
            return model_reply([call("retry-write", "write_file", write_args(FINAL, FIRST))])
        assert step == 6, "retry exceeded the three-request read/write/final sequence"
        assert json.loads(tools["retry-write"])["sha256"] == sha(FINAL), tools
        assert target.read_bytes() == FINAL.encode()
        return model_reply(text=ANSWER)


def guard_receipts(root, inspect, retry, token, assert_inert):
    # All Desktop owners have exited. Mutate only the fixture's audit row,
    # leaving the real checkpoint, paired receipts and actual file intact.
    db = root / "state" / "conversations.sqlite"
    with closing(sqlite3.connect(db)) as conn:
        rows = conn.execute(
            "SELECT id, call_id, stage, result_sequence FROM tool_records WHERE chat='css' ORDER BY id"
        ).fetchall()
        assert [row[1] for row in rows] == ["first-write", "stale-write"], rows
        [(first_id, _, stage, sequence), (second_id, _, _, other_sequence)] = rows
        assert stage == "committed" and sequence != other_sequence
        try:
            with conn:
                conn.executemany("UPDATE tool_records SET result_sequence=? WHERE id=?",
                                 [(other_sequence, first_id), (sequence, second_id)])
            broken = inspect()["outcomes"][-1]
            if "retryRun" in broken:
                print("RED guard: count matched but swapped receipt sequences still offered retry", flush=True)
                return False
            check_blocked_correction(broken)
            blocked = retry(token)
            assert blocked["result"]["status"] == "busy", blocked
            assert not blocked["approvals"] and not blocked["starts"], blocked
            assert_inert()
        finally:
            with conn:
                conn.executemany("UPDATE tool_records SET result_sequence=? WHERE id=?",
                                 [(sequence, first_id), (other_sequence, second_id)])
        assert inspect()["outcomes"][-1]["retryRun"] == token
        [(name, result)] = conn.execute("SELECT name,result FROM tool_records WHERE id=?", (first_id,)).fetchall()
        for column, damaged, original in (("stage", "interrupted", stage),
                                          ("result_sequence", other_sequence, sequence),
                                          ("name", "read_file", name),
                                          ("result", result + " ", result)):
            try:
                with conn:
                    conn.execute(f"UPDATE tool_records SET {column}=? WHERE id=?", (damaged, first_id))
                broken = inspect()
                blocked = retry(token)
                assert_inert()
                assert not blocked["approvals"] and not blocked["starts"], blocked
                if blocked["result"]["text"] == CONSUMED:
                    print(f"RED guard: explicit retry admitted with damaged {column} audit", flush=True)
                    return False
                check_blocked_correction(broken["outcomes"][-1])
                assert blocked["result"]["status"] == "busy", blocked
            finally:
                with conn:
                    conn.execute(f"UPDATE tool_records SET {column}=? WHERE id=?", (original, first_id))
            assert inspect()["outcomes"][-1]["retryRun"] == token
    print("PASS guard: swapped/duplicate sequence, interrupted stage, wrong tool and changed bytes blocked retry",
          flush=True)
    return True


def check_blocked_correction(outcome):
    assert "retryRun" not in outcome and not outcome["canContinue"], outcome
    assert outcome["retryBlocked"] == "tool_receipts", outcome
    assert "工具记录" in outcome["text"] and "下一步：依据已有结果继续" not in outcome["text"], outcome


def read_outcomes(library, root):
    sdk = SDK(library)
    sdk.lib.dc_read_view.argtypes, sdk.lib.dc_read_view.restype = [S, S], P
    payload = wire(dict(op="chat.outcomes", chat=CHAT.decode()))
    reply = sdk.take(sdk.lib.dc_read_view(os.fsencode(root / "state"), payload))
    assert reply["ok"], reply
    return reply["data"]


def interrupt_saved_batch(library, root, command):
    with subprocess.Popen([*command, "start"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True) as owner:
        try:
            deadline = time.monotonic() + 12
            while not (root / "boundary").exists() and owner.poll() is None and time.monotonic() < deadline:
                time.sleep(.03)
            assert (root / "boundary").exists() and owner.poll() is None
            live = checkpoint(root)
            assert live["active"] and read_outcomes(library, root) == []
            print("PASS live owner has no cold interruption action", root.name, flush=True)
        finally:
            if owner.poll() is None:
                owner.kill()
            stdout, stderr = owner.communicate(timeout=5)
    assert owner.returncode == -signal.SIGKILL, (owner.returncode, stdout, stderr)
    assert checkpoint(root) == live


def saved_sibling(library, root, target, peer, command, invoke):
    interrupt_saved_batch(library, root, command)
    saved = checkpoint(root)
    assert saved["active"] and not saved.get("pending") and "repair" not in saved, saved
    assert saved["rounds"] == 1 and len(peer.requests) == 2 and not peer.errors, saved
    proposal, written = saved["messages"][-2:]
    assert [call["id"] for call in proposal["tool_calls"]] == ["first-write", "stale-write"], proposal
    assert written["tool_call_id"] == "first-write", written
    receipt = json.loads(written["content"])
    assert receipt["status"] == "written" and receipt["sha256"] == sha(FIRST), receipt

    audit = "SELECT call_id,stage,result_sequence FROM tool_records WHERE chat='css' ORDER BY id"
    effects = "SELECT call_id,state,before_hash,after_hash FROM file_operations WHERE chat='css' ORDER BY proposal"
    first_position = len(saved["messages"]) - 1
    rows = read_sql(root, audit)
    assert rows == [("first-write", "committed", first_position), ("stale-write", "proposed", None)], rows
    first_effect = ("first-write", "applied", sha(BEFORE), sha(FIRST))
    assert read_sql(root, effects) == [first_effect]
    assert target.read_bytes() == FIRST.encode()
    print(json.dumps(dict(event="after SIGKILL", case=peer.scenario, run=saved["_dunlin_run"],
                          rounds=saved["rounds"], modelRequests=len(peer.requests), audit=rows,
                          effects=[first_effect], receipt=receipt)), flush=True)

    expected_effects = [first_effect]
    if peer.scenario == "saved-sibling-external":
        target.write_bytes(EXTERNAL.encode())
    elif peer.scenario == "saved-sibling-no-history":
        with closing(sqlite3.connect(root / "state" / "conversations.sqlite")) as conn, conn:
            removed = conn.execute("DELETE FROM file_operations WHERE id=? AND state='applied'",
                                   (receipt["operation_id"],))
            assert removed.rowcount == 1
        expected_effects = []

    paired = read_sql(root, "SELECT arguments,result FROM tool_records WHERE chat='css' AND call_id='first-write'")
    assert paired == [(proposal["tool_calls"][0]["function"]["arguments"], written["content"])], paired
    assert checkpoint(root) == saved and read_sql(root, effects) == expected_effects
    peer.interrupted_file = file_stamp(target)
    inspected = invoke("inspect")
    assert len(inspected["outcomes"]) == 1, inspected["outcomes"]
    [interrupted] = inspected["outcomes"]
    assert interrupted["interruptionKind"] == "tool_batch" and interrupted["resumeRun"] == saved["_dunlin_run"]
    assert not interrupted.get("requiresRecovery") and interrupted["through"] == first_position
    print(json.dumps(dict(event="before resume", case=peer.scenario, outcomes=inspected["outcomes"],
                          chats=inspected["chats"], recovery=inspected["recovery"], effects=expected_effects,
                          fileSHA256=hashlib.sha256(peer.interrupted_file[0]).hexdigest())), flush=True)
    if peer.scenario == "saved-sibling-no-history":
        with closing(sqlite3.connect(root / "state" / "conversations.sqlite")) as conn:
            with conn:
                conn.execute("UPDATE tool_records SET result='mismatched audit' WHERE call_id='first-write'")
            assert read_outcomes(library, root) == []
            with conn:
                conn.execute("UPDATE tool_records SET result=? WHERE call_id='first-write'", (written["content"],))
            assert read_outcomes(library, root) == [interrupted]

    result = invoke("resume")
    closed = checkpoint(root)
    assert closed["_dunlin_run"] == saved["_dunlin_run"] and not closed["active"] and not closed.get("pending"), closed
    assert closed["messages"][:len(saved["messages"])] == saved["messages"]
    assert not any(row.get("resumeRun") for row in result["outcomes"])
    tools = check_prefix(closed["messages"])
    conflict = json.loads(tools["stale-write"])
    rows, operations = read_sql(root, audit), read_sql(root, effects)
    assert rows[:2] == [("first-write", "committed", first_position),
                        ("stale-write", "committed", first_position + 1)], rows
    print(json.dumps(dict(event="after resume", status=result["result"]["status"],
                          modelRequests=len(peer.requests), starts=result["starts"],
                          approvals=result["approvals"], conflict=conflict, audit=rows,
                          effects=operations, fileSHA256=hashlib.sha256(target.read_bytes()).hexdigest())),
          flush=True)
    stale_approval = write_args(FINAL, BEFORE)
    if result["result"]["status"] == "failed" and len(peer.requests) == 2:
        assert result["result"].get("retryRun") == saved["_dunlin_run"], result
        assert result["starts"] == ["stale-write"] and result["approvals"] == [stale_approval], result
        assert operations == expected_effects and file_stamp(target) == peer.interrupted_file
        if peer.scenario != "saved-sibling":
            print(f"PASS {peer.scenario}: no correction request, no replay, no file effect", flush=True)
            return True
        print("RED saved sibling: terminal digest_mismatch before correction dispatch; first write preserved",
              flush=True)
        return False

    assert result["result"]["status"] == "completed" and result["result"]["text"] == ANSWER, result
    assert len(peer.requests) == 5 and closed["rounds"] == 4
    assert result["starts"] == ["stale-write", "retry-read", "retry-write"], result
    assert result["approvals"] == [stale_approval, write_args(FINAL, FIRST)], result
    assert operations == [first_effect, ("retry-write", "applied", sha(FIRST), sha(FINAL))], operations
    assert target.read_bytes() == FINAL.encode()
    print("PASS saved sibling: original write preserved, correction dispatched and remaining edit freshly approved",
          flush=True)
    return True


def saved_pending_effect(library, root, target, peer, command, invoke):
    interrupt_saved_batch(library, root, command)
    saved = checkpoint(root)
    stamp = file_stamp(target)
    assert saved["pending"] == "first-write" and stamp[0] == FIRST.encode()
    [unknown] = invoke("inspect")["outcomes"]
    assert unknown["requiresRecovery"] and not unknown.get("resumeRun") and not unknown.get("retryRun")
    actual = checkpoint(root)
    assert actual["status"] == 5 and "replay" in actual["detail"]
    assert actual == dict(saved, status=5, detail=actual["detail"])
    assert len(peer.requests) == 2 and file_stamp(target) == stamp
    result = invoke("resume")
    assert result["result"]["status"] == "unknown" and not result["starts"] and not result["approvals"]
    assert len(peer.requests) == 2 and file_stamp(target) == stamp
    print("PASS interrupted pending effect requires explicit recovery and never replays", flush=True)
    return True


def scenario(library, root, name):
    target = root / "work" / PATH
    target.parent.mkdir(parents=True)
    target.write_bytes(BEFORE.encode())
    (root / "state").mkdir(mode=0o700)
    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.root, peer.scenario = root, name
        peer.requests, peer.errors, peer.receipts = [], [], None
        peer.sent, peer.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        command = [sys.executable, "-Bu", __file__, library, "--worker", str(root), str(peer.server_port)]

        def invoke(mode, *args):
            out = subprocess.check_output([*command, mode, *args], text=True, timeout=25)
            assert not peer.errors, peer.errors
            return json.loads(out)

        try:
            if name in SAVED_SIBLING_CASES:
                return saved_sibling(library, root, target, peer, command, invoke)
            if name == "saved-pending-effect":
                return saved_pending_effect(library, root, target, peer, command, invoke)
            if name == "crash":
                with subprocess.Popen([*command, "start"], stdout=subprocess.DEVNULL) as start:
                    try:
                        assert peer.sent.wait(10), peer.errors
                        start.kill()
                        assert start.wait(timeout=5) == -signal.SIGKILL
                    finally:
                        if start.poll() is None:
                            start.kill()
                        peer.release.set()
                active = checkpoint(root)
                assert active["active"] and active["repair"]["phase"] == "used", active
                premature = invoke("stale", active["_dunlin_run"])
                assert premature["result"]["status"] == "busy", premature
                assert not premature["approvals"] and not premature["starts"]
                assert checkpoint(root)["repair"]["phase"] == "used"
                settled = invoke("resume")
                assert settled["result"]["status"] == "completed" and settled["result"]["text"] == ANSWER, settled
                assert settled["approvals"] == [write_args(FINAL, FIRST)]
                assert settled["starts"] == ["retry-read", "retry-write"]
                assert sorted(row["call"] for row in settled["receipts"]) == ["first-write","retry-write"]
                assert len(peer.requests) == 6 and target.read_bytes() == FINAL.encode()
                assert not checkpoint(root)["active"]
                print("PASS explicit resume after model interruption preserved the original write and authorized only the edit")
                return True
            else:
                initial = invoke("start")
                assert initial["result"]["status"] == "failed" and initial["result"].get("retryRun"), initial
                assert initial["approvals"] == [write_args(FIRST, BEFORE), write_args(FINAL, BEFORE)], initial
                assert initial["starts"] == ["first-write", "stale-write"], initial
                settled = invoke("inspect")

            assert peer.sent.is_set() and len(peer.requests) == 3 and not peer.errors, peer.errors
            assert file_stamp(target) == peer.interrupted_file
            original = settled["messages"]
            [first_receipt] = settled["receipts"]
            assert first_receipt["call"] == "first-write" and first_receipt["state"] == "applied", first_receipt
            saved = checkpoint(root)
            assert not saved["active"] and not saved.get("pending"), saved
            assert saved["rounds"] == 2 and saved["repair"]["phase"] == "used" and saved["repair"]["kind"] == "observation", saved
            check_prefix(saved["messages"], peer.receipts)
            failed = settled["outcomes"][-1]
            token = failed["retryRun"]
            assert failed["canContinue"] and token == saved["_dunlin_run"], failed
            print(f"{name}: durable failure observation; cold outcome {failed['detail']!r}; "
                  f"{saved['rounds']} rounds; retryRun available", flush=True)

            def assert_inert():
                assert len(peer.requests) == 3 and file_stamp(target) == peer.interrupted_file

            wrong = ("0" if token[0] != "0" else "1") + token[1:]
            assert invoke("stale", wrong)["result"]["status"] == "busy"
            assert_inert()
            if name == "guard" and not guard_receipts(
                root, lambda: invoke("inspect"), lambda key: invoke("stale", key), token, assert_inert
            ):
                return False
            result = invoke("retry", token)
            if result["result"]["text"] == CONSUMED:
                assert result["result"]["status"] == "failed"
                assert result["messages"] == original and len(peer.requests) == 3
                assert not result["approvals"] and not result["starts"]
                assert result["receipts"] == settled["receipts"]
                assert file_stamp(target) == peer.interrupted_file
                print(f"RED {name}: explicit retry failed before model dispatch with {CONSUMED!r}", flush=True)
                return False
            if name == "budget":
                assert result["result"]["status"] == "budget", result
                assert result["messages"] == original and len(peer.requests) == 3
                assert not result["approvals"] and not result["starts"]
                assert result["receipts"] == settled["receipts"]
                assert checkpoint(root)["rounds"] == 2 and file_stamp(target) == peer.interrupted_file
                print("PASS budget: correction at the round cap made no request or effect", flush=True)
                return True
            assert result["result"]["status"] == "completed" and result["result"]["text"] == ANSWER, result
            assert result["messages"][:len(original)] == original, result
            assert result["approvals"] == [write_args(FINAL, FIRST)], result
            assert result["starts"] == ["retry-read", "retry-write"], result
            assert len(peer.requests) == 6 and checkpoint(root)["rounds"] == 5
            receipts_by_call = {row["call"]: row for row in result["receipts"]}
            assert len(result["receipts"]) == 2 and set(receipts_by_call) == {"first-write", "retry-write"}
            assert receipts_by_call["first-write"] == first_receipt
            assert receipts_by_call["retry-write"]["state"] == "applied"
            assert target.read_bytes() == FINAL.encode()
            grants = read_sql(root, "SELECT id,args,allowed FROM grant_records WHERE chat='css' ORDER BY id")
            assert len(grants) == 3 and [json.loads(row[1]) for row in grants] == [
                write_args(FIRST, BEFORE), write_args(FINAL, BEFORE), write_args(FINAL, FIRST)]
            assert all(row[2] for row in grants), grants
            final_stamp = file_stamp(target)
            repeated = invoke("stale", token)
            assert repeated["result"]["status"] == "busy" and repeated["messages"] == result["messages"]
            assert len(peer.requests) == 6 and file_stamp(target) == final_stamp
            print(f"PASS {name}: original messages and receipts, five rounds, one fresh write approval, "
                  "no replay, stale retry inert", flush=True)
            return True
        finally:
            peer.release.set()
            peer.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda value: str(Path(value).resolve(strict=True)))
    cases = ("transport", "crash", "budget", "guard", *SAVED_SIBLING_CASES, "saved-pending-effect")
    parser.add_argument("--scenario", choices=("all", *cases), default="all")
    parser.add_argument("--worker", nargs="+", help=argparse.SUPPRESS)
    args = parser.parse_args()
    assert sys.platform == "darwin"
    if args.worker:
        root, port, mode, *token = args.worker
        worker(args.library, Path(root), int(port), mode, *token)
        return 0
    with tempfile.TemporaryDirectory(prefix="dunlin-interrupted-correction-") as tmp:
        selected = cases if args.scenario == "all" else (args.scenario,)
        results = [scenario(args.library, Path(tmp) / case, case) for case in selected]
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
