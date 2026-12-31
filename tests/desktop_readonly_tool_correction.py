"""Reproduce an invalid grep after already committed read-only work."""
import argparse
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading

from desktop_provider_context_recovery import (
    SECRET, SDK, Peer, assert_paired, check_receipt, output, tool_results, wire,
)


PROMPT = "Read the three files once. Report their numbers, and use grep only if necessary."
FILES = dict((f"{name}.txt", f"{name.upper()}={value}\n")
             for name, value in (("alpha", 207), ("bravo", 514), ("charlie", 991)))
FACTS = "The files report ALPHA=207, BRAVO=514, and CHARLIE=991."
DISCLOSURE = "The first grep was rejected before execution."
OLD_ERROR = "correction requires one new call to the rejected tool"


def proposal(tool, ident, args, index):
    call = dict(type="function", id=ident, function=dict(name=tool, arguments=json.dumps(args)))
    return 200, tool, output(dict(content=None, tool_calls=[call]), index, "tool_calls")


class CorrectionPeer(Peer):
    def response(self, request, _size):
        peer = self.server
        index = len(peer.requests)
        messages = request["messages"]
        assert_paired(messages)
        assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
        receipts = tool_results(messages)
        if peer.mode == "no-observations":
            if index == 1:
                return proposal("grep", "original-invalid", dict(pattern="("), index)
            assert index == 2 and len(receipts) == 1 and receipts[0][0] == "original-invalid"
            return 200, "answer", output(dict(content="No files verified. " + DISCLOSURE), index)
        if index <= 3:
            assert len(receipts) == index - 1
            return proposal("read_file", f"read-{index}", dict(path=list(FILES)[index - 1]), index)
        for ordinal, ((ident, raw), (path, text)) in enumerate(zip(receipts, FILES.items()), 1):
            assert ident == f"read-{ordinal}"
            check_receipt(path, text, raw)
        if index == 4:
            assert len(receipts) == 3
            return proposal("grep", "original-invalid", dict(pattern="("), index)
        assert receipts[3][0] == "original-invalid" and "Invalid arguments." in receipts[3][1]
        if index == 5:
            if peer.mode == "answer":
                return 200, "answer", output(dict(content=FACTS + " " + DISCLOSURE), index)
            if peer.mode == "alternative":
                return proposal("list_files", "new-read-only", dict(path=""), index)
            if peer.mode == "reused-id":
                return proposal("list_files", "read-2", dict(path=""), index)
            if peer.mode == "effectful-alternative":
                known = {tool["function"]["name"] for tool in request.get("tools", [])}
                if not peer.before:
                    assert "write_file" in known
                return proposal("write_file", "blocked-write", dict(
                    path="must-not-exist.txt", text="unauthorized", expected_sha256="new"), index)
            return proposal("grep", "new-corrected-grep", dict(pattern="ALPHA", path="alpha.txt"), index)
        assert index == 6 and len(receipts) == 5, list(dict(receipts))
        call, raw = receipts[4]
        assert (peer.mode == "alternative" and call == "new-read-only"
                and all(path in raw for path in FILES)) or (
            peer.mode == "same-tool" and call == "new-corrected-grep" and FILES["alpha.txt"].strip() in raw)
        return 200, "answer", output(dict(content=FACTS + " " + DISCLOSURE), index)


def state_rows(state, denied=False):
    with closing(sqlite3.connect(state / "conversations.sqlite")) as db:
        state_json, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        rows = db.execute("""SELECT run,call_id,name,stage,outcome,result
                             FROM tool_records WHERE chat='owned' ORDER BY id""").fetchall()
        run_id, = db.execute("SELECT id FROM run_records WHERE chat='owned'").fetchone()
        grants, = db.execute("SELECT count(*) FROM grant_records WHERE chat='owned'").fetchone()
        if denied:
            assert grants == 1 and db.execute("SELECT allowed FROM grant_records WHERE chat='owned'").fetchone() == (0,)
        else:
            assert not grants
    return state_json, rows, run_id


def run(sdk, base, mode, before):
    # 桌面端共用纠错和新调用复审逻辑，历史版本仍由 --expect-before 严格核验。
    current = (sys.platform == "darwin" or sys.platform.startswith("linux")) and not before
    root = base / mode
    state, work = root / "state", root / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in FILES.items():
        (work / path).write_text(text)
        (work / path).chmod(0o444)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), CorrectionPeer) as peer:
        peer.mode, peer.requests, peer.errors = mode, [], []
        peer.before = before
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned read-only validation", os.fsencode(work))
                config = wire(dict(
                    base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-grep",
                    protocol="chat", stream=False, desktop_file_profile="dsh-rc3",
                    desktop_tools="ask" if mode == "effectful-alternative" else "readOnly",
                ))
                result = sdk.take(
                    sdk.lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, SECRET))
            finally:
                sdk.lib.dc_close(store)
            assert not peer.errors, peer.errors
            denied = current and mode == "effectful-alternative"
            state_json, rows, run_id = state_rows(state, denied)
            messages = json.loads(state_json)["messages"]
            assert_paired(messages)
            assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
            read_count = 0 if mode == "no-observations" else len(FILES)
            for index, ((run, call, tool, stage, outcome, raw), (path, text)) in enumerate(
                zip(rows[:read_count], FILES.items()), 1
            ):
                assert (run, call, tool, stage, outcome) == (
                    run_id, f"read-{index}", "read_file", "committed", "completed")
                assert tool_results(messages)[index - 1] == (call, raw)
                check_receipt(path, text, raw)
            rejected = rows[read_count]
            assert rejected[0] == run_id and rejected[1:4] == ("original-invalid", "grep", "not_executed"), rejected
            phases = [row["phase"] for row in peer.requests]
            print(json.dumps(dict(case=mode, status=result["status"], text=result["text"], phases=phases,
                                  receipts=[row[1:5] for row in rows])), flush=True)
            strict = mode in ("effectful-alternative", "reused-id", "no-observations")
            if denied:
                assert result == dict(status="denied", text="permission denied"), result
                assert len(rows) == 5 and rows[-1][1:5] == ("blocked-write", "write_file", "denied", "denied")
                assert len(phases) == 5 and not (work / "must-not-exist.txt").exists()
            elif current and mode == "reused-id":
                assert result["status"] == "failed" and result["text"] == "continuation requires fresh tool call IDs"
                assert len(rows) == 4 and len(phases) == 5
            elif current and mode == "no-observations":
                assert result["status"] == "completed" and result["text"] == "No files verified. " + DISCLOSURE
                assert len(rows) == 1 and len(phases) == 2
            elif strict or (before and mode != "same-tool"):
                assert result == dict(status="failed", text=OLD_ERROR), result
                assert len(rows) == read_count + 1 and len(phases) == read_count + 2
            else:
                assert result["status"] == "completed" and result["text"] == FACTS + " " + DISCLOSURE, result
                assert messages[-1]["content"] == result["text"] and messages[-1]["role"] == "assistant"
                if mode == "answer":
                    assert len(rows) == 4 and len(phases) == 5
                else:
                    expected = ("new-read-only", "list_files") if mode == "alternative" else ("new-corrected-grep", "grep")
                    assert len(rows) == 5 and len(phases) == 6
                    assert rows[4][:5] == (run_id, *expected, "committed", "completed"), rows[4][:5]
            assert {item.name: item.read_text() for item in work.iterdir()} == FILES
            count = len(peer.requests)
            reopened = sdk.lib.dc_open(os.fsencode(state))
            assert reopened
            sdk.lib.dc_close(reopened)
            assert count == len(peer.requests) and state_rows(state, denied) == (state_json, rows, run_id)
        finally:
            peer.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--expect-before", action="store_true")
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    fn = sdk.lib.dc_run_with_secret
    fn.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p, C.c_char_p]
    fn.restype = C.c_void_p
    with tempfile.TemporaryDirectory(prefix="readonly-tool-correction-", dir=args.scratch) as folder:
        for mode in ("answer", "alternative", "same-tool", "effectful-alternative", "reused-id", "no-observations"):
            run(sdk, Path(folder), mode, args.expect_before)


if __name__ == "__main__":
    main()
