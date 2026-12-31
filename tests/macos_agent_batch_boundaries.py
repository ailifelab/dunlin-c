#!/usr/bin/env python3
"""Verify validation-batch budgets and durable recovery on the macOS candidate."""
import argparse
from contextlib import closing
import ctypes as C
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
import traceback

from desktop_interrupted_correction import Approval, Cancel, Event, Hooks, call, model_reply
from desktop_skill_draft_management import SDK, wire

CHAT = b"batch-boundaries"
PROMPT = "Read the owned fixture without changing it."
BODY = "owned fixture\n"


def proposals(round_number, all_invalid, exec_batch):
    batch = [
        call(f"{round_number}-bad-type", "read_file", {"path": 7}),
        call(f"{round_number}-missing", "read_file", {}),
        call(f"{round_number}-last", "read_file", {} if all_invalid else {"path": "owned.txt"}),
    ]
    if exec_batch:
        for index in range(3 if all_invalid else 2):
            batch[index] = call(batch[index]["id"], "exec",
                                {"executable": "node", "argv": ["--check", "owned.txt"]})
    return batch


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        fixture = self.server
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = payload["messages"]
            assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
            fixture.requests.append(messages)
            step = len(fixture.requests)
            exec_batch = fixture.scenario.startswith("exec-")
            scenario = fixture.scenario.removeprefix("exec-")
            repeated = scenario == "budget"
            if step == 1 or (step == 2 and repeated):
                calls = proposals(step, repeated or scenario == "identical", exec_batch)
                # Distinct observations exercise the round budget. The original
                # three identical exec proposals exercise the earlier stop.
                if exec_batch and repeated:
                    for i, item in enumerate(calls):
                        item["function"]["arguments"] = json.dumps(
                            {"executable": "node", "argv": ["--check", f"owned-{i}.txt"]})
                if scenario == "denied" or (scenario.startswith("save-") and scenario != "save-failure"):
                    calls[-1] = call("1-denied", "write_file", {
                        "path": "must-not-exist.txt", "text": "owned fixture", "expected_sha256": "new",
                    })
                reply = model_reply(calls[:1] if scenario == "single" else calls)
            else:
                assert step == 2, step
                reply = model_reply(text="The owned file was read.")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(reply)))
            self.end_headers()
            self.wfile.write(reply)
        except Exception:
            fixture.errors.append(traceback.format_exc())
            self.send_error(400)


def worker(library, root, scenario, phase, port):
    sdk = SDK(library)
    lib = sdk.lib
    P, S = C.c_void_p, C.c_char_p
    lib.dc_run_with_secret.argtypes, lib.dc_run_with_secret.restype = [P, S, S, S, P, S], P
    store = lib.dc_open(os.fsencode(root / "state"))
    assert store
    starts, validated, approvals = [], [], []
    scenario = scenario.removeprefix("exec-")

    @Event
    def event(_, name, payload):
        if name == b"tool.start":
            starts.append(payload.decode())
        if name == b"tool.invalid_arguments":
            validated.append(payload.decode())
            if phase == "start" and scenario == "crash":
                # The loop emits this event after the validation receipt commit.
                os.kill(os.getpid(), signal.SIGKILL)

    @Approval
    def approve(_, name, _args):
        approvals.append(name.decode())
        return 0

    hooks = Hooks(None, event, approve, Cancel())
    try:
        if phase == "start":
            assert lib.dc_add_chat(store, CHAT, b"Owned batch", os.fsencode(root / "work"))
            if scenario.startswith("save-"):
                with closing(sqlite3.connect(root / "state/conversations.sqlite")) as db, db:
                    db.execute("""CREATE TRIGGER reject_first_receipt BEFORE UPDATE OF state ON chats
                        WHEN json_array_length(NEW.state, '$.messages') = 3
                        BEGIN SELECT RAISE(ABORT, 'owned receipt fault'); END""")
        # 这里直接提出 read_file 等旧协议调用，必须启用原工具，才能验证参数错误和批次恢复。
        profile = wire(dict(base_url=f"http://127.0.0.1:{port}/v1", model="fixture", protocol="chat",
                            desktop_file_profile="dsh-rc3",
                            desktop_auth="none", desktop_tools="ask", timeout_ms=4000,
                            max_rounds=2, stream=False))
        result = sdk.take(lib.dc_run_with_secret(store, CHAT, profile,
            PROMPT.encode() if phase == "start" else None, C.byref(hooks), b""))
        print(json.dumps(dict(result=result, starts=starts, validated=validated, approvals=approvals)))
    finally:
        lib.dc_close(store)


def saved(root, chat=CHAT, database=sqlite3):
    uri = (root / "state/conversations.sqlite").as_uri()
    with closing(database.connect(uri + "?mode=ro", uri=True)) as db:
        [(raw,)] = db.execute("SELECT state FROM chats WHERE id=?", (chat.decode(),)).fetchall()
        records = db.execute("SELECT call_id,stage,result FROM tool_records WHERE chat=? ORDER BY id",
                             (chat.decode(),)).fetchall()
    return json.loads(raw), records


def tool_pairs(messages):
    return [(row["tool_call_id"], row["content"]) for row in messages if row["role"] == "tool"]


def run_case(library, root, name):
    (root / "work").mkdir(parents=True)
    (root / "state").mkdir(mode=0o700)
    target = root / "work/owned.txt"
    target.write_text(BODY)
    initial_stat = target.stat()
    exec_batch = name.startswith("exec-")
    scenario = name.removeprefix("exec-")
    feedback_failure = "cannot checkpoint validation feedback"
    invalid_prefix = "Invalid arguments. " + (
        "exec.executable must be an absolute path." if exec_batch else "path must stay within the bound working folder")
    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.scenario, peer.requests, peer.errors = name, [], []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()

        def invoke(phase):
            return subprocess.run([sys.executable, "-Bu", __file__, library, "--worker", str(root),
                                   name, phase, str(peer.server_port)],
                                  text=True, capture_output=True, timeout=20)

        def outcome(process):
            assert process.returncode == 0, process
            result = json.loads(process.stdout)
            assert result["approvals"] == (["write_file"] if scenario == "denied" else []), result
            return result

        try:
            first = invoke("start")
            checkpoint, receipts = saved(root)
            assert not peer.errors, peer.errors
            if scenario == "identical":
                report = outcome(first)
                assert report["result"]["status"] == "failed" and len(peer.requests) == 1, report
                assert "identical arguments 3 consecutive times" in report["result"]["text"]
                assert not report["starts"] and report["validated"] == ["1-bad-type", "1-missing", "1-last"]
                assert len(receipts) == 3 and all(stage == "not_executed" for _, stage, _ in receipts)
                assert tool_pairs(checkpoint["messages"]) == [(k, v) for k, _, v in receipts]
                print("PASS three identical invalid arguments stop without another request or effect.")
            elif scenario == "single":
                report = outcome(first)
                assert report["result"] == {"status": "completed", "text": "The owned file was read."} and len(peer.requests) == 2, report
                assert report["validated"] == ["1-bad-type"] and not report["starts"], report
                pairs = tool_pairs(checkpoint["messages"])
                assert len(pairs) == 1 and pairs[0][1].startswith(invalid_prefix), pairs
                assert receipts == [(pairs[0][0], "not_executed", pairs[0][1])]
                assert pairs == tool_pairs(peer.requests[1])
                print("PASS single bare executable retained the original corrective model request.")
            elif scenario == "denied":
                report = outcome(first)
                assert report["result"]["status"] == "denied" and len(peer.requests) == 1, report
                assert report["validated"] == ["1-bad-type", "1-missing"] and not report["starts"], report
                assert [stage for _, stage, _ in receipts] == ["not_executed", "not_executed", "denied"]
                assert not (target.parent / "must-not-exist.txt").exists()
                print("PASS a denied write sibling received its own approval and had no effect.")
            elif scenario == "budget":
                report = outcome(first)
                assert report["result"]["status"] == "budget", report
                assert report["result"]["text"] == "model round limit reached", report
                assert not report["starts"] and len(report["validated"]) == 6, report
                assert len(peer.requests) == checkpoint["rounds"] == 2
                assert checkpoint["active"] is False
                assert len(receipts) == 6 and all(stage == "not_executed" for _, stage, _ in receipts)
                assert tool_pairs(peer.requests[1]) == tool_pairs(checkpoint["messages"])[:3]
                assert tool_pairs(checkpoint["messages"]) == [(key, value) for key, _, value in receipts]
                print("PASS repeated invalid batch reached the two-request budget with six paired receipts and zero dispatches.")
            elif scenario == "mixed":
                report = outcome(first)
                assert report["result"]["status"] == "completed" and report["starts"] == ["1-last"], report
                assert report["validated"] == ["1-bad-type", "1-missing"], report
                pairs = tool_pairs(checkpoint["messages"])
                assert len(peer.requests) == 2 and pairs == tool_pairs(peer.requests[1])
                assert [stage for _, stage, _ in receipts] == ["not_executed", "not_executed", "committed"]
                assert all(value.startswith(invalid_prefix) for _, value in pairs[:2])
                assert json.loads(pairs[-1][1])["text"] == BODY
                print("PASS two missing executable paths settled; the independent read ran once in the original batch.")
            else:
                assert len(peer.requests) == checkpoint["rounds"] == 1 and checkpoint["active"] is True
                assert len(receipts) == 3 and not checkpoint.get("pending")
                before = tool_pairs(checkpoint["messages"])
                if scenario == "crash":
                    assert first.returncode == -signal.SIGKILL, first
                    assert before == [(receipts[0][0], receipts[0][2])]
                    assert receipts[0][1] == "not_executed" and before[0][1].startswith(invalid_prefix)
                else:
                    report = outcome(first)
                    assert report["result"]["status"] == "failed", report
                    assert feedback_failure == report["result"]["text"], report
                    assert not report["starts"] and not report["validated"] and not before, report
                    with closing(sqlite3.connect(root / "state/conversations.sqlite")) as db, db:
                        db.execute("DROP TRIGGER reject_first_receipt")
                        # 保存故障只能复核本次原始提案。独立注入授权、已派发、未知结果和损坏证据。
                        if scenario.startswith("save-") and scenario != "save-failure":
                            assert db.execute("SELECT count(*) FROM desktop_validation_faults").fetchone()==(1,)
                            if scenario == "save-dispatched":
                                db.execute("INSERT INTO macos_dispatch_admissions(chat,run,proposal,call_id) "
                                           "SELECT chat,run,proposal,call_id FROM tool_records WHERE name='write_file'")
                            elif scenario == "save-unknown":
                                db.execute("UPDATE tool_records SET outcome='unknown' WHERE name='write_file'")
                            elif scenario == "save-grant":
                                db.execute("UPDATE tool_records SET grant_id=17 WHERE name='write_file'")
                            elif scenario == "save-mismatch":
                                db.execute("UPDATE desktop_validation_faults SET checkpoint=zeroblob(64)")
                            elif scenario == "save-missing":
                                db.execute("DELETE FROM desktop_validation_faults")
                            elif scenario == "save-changed":
                                db.execute("UPDATE tool_records SET arguments='{}' WHERE name='write_file'")
                if scenario.startswith("save-") and scenario != "save-failure":
                    if scenario == "save-approval":
                        process=invoke("resume")
                        assert process.returncode == 0, process
                        report=json.loads(process.stdout)
                        assert report["result"]["status"] == "denied" and not report["starts"],report
                        assert report["approvals"] == ["write_file"] and report["validated"] == ["1-bad-type", "1-missing"],report
                        with closing(sqlite3.connect(root / "state/conversations.sqlite")) as db:
                            assert db.execute("SELECT count(*) FROM desktop_validation_faults").fetchone()==(0,)
                    else:
                        for _ in range(2):
                            report=outcome(invoke("resume"))
                            assert report["result"]["status"] == "busy" and not report["starts"] and not report["validated"],report
                    assert not (target.parent / "must-not-exist.txt").exists() and len(peer.requests)==1
                    assert target.stat().st_mtime_ns==initial_stat.st_mtime_ns and target.read_text()==BODY
                    print(f"PASS {name} kept the write unexecuted and granted no prior authority.")
                    return
                report = outcome(invoke("resume"))
                assert report["result"]["status"] == "completed" and report["starts"] == ["1-last"], report
                assert report["validated"] == (["1-missing"] if before else ["1-bad-type", "1-missing"]), report
                result, after = saved(root)
                assert result["active"] is False and result["rounds"] == len(peer.requests) == 2
                assert not peer.errors, peer.errors
                assert [(key, stage) for key, stage, _ in after] == [
                    ("1-bad-type", "not_executed"), ("1-missing", "not_executed"), ("1-last", "committed")]
                pairs = tool_pairs(result["messages"])
                assert pairs[:len(before)] == before and pairs == tool_pairs(peer.requests[1])
                assert pairs == [(key, value) for key, _, value in after]
                assert json.loads(pairs[-1][1])["text"] == BODY
                print(f"PASS {name} resumed the original batch in another process with one read and no replay.")
            final_stat = target.stat()
            assert (final_stat.st_ino, final_stat.st_mtime_ns) == (initial_stat.st_ino, initial_stat.st_mtime_ns)
            assert target.read_text() == BODY
        finally:
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    scenarios = ("budget", "crash", "save-failure", "save-approval", "save-dispatched",
                 "save-unknown", "save-grant", "save-mismatch", "save-missing", "save-changed")
    exec_scenarios = ("exec-identical", "exec-budget", "exec-crash", "exec-save-failure", "exec-mixed", "exec-denied", "exec-single")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda text: str(Path(text).resolve(strict=True)))
    parser.add_argument("--case", choices=scenarios + exec_scenarios)
    parser.add_argument("--exec-batches", action="store_true")
    parser.add_argument("--worker", nargs=4, help=argparse.SUPPRESS)
    args = parser.parse_args()
    assert sys.platform == "darwin"
    if args.worker:
        root, scenario, phase, port = args.worker
        worker(args.library, Path(root), scenario, phase, port)
    else:
        with tempfile.TemporaryDirectory(prefix="dunlin-batch-boundaries-") as stage:
            for name in (args.case,) if args.case else exec_scenarios if args.exec_batches else scenarios:
                run_case(args.library, Path(stage) / name, name)
