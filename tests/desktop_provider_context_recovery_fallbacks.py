"""Exercise prior-turn and single-receipt provider-overflow fallback paths."""
import argparse
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import re
import sqlite3
import tempfile
import threading

from desktop_provider_context_recovery import (
    CHECKPOINT, ERROR_DETAIL, SECRET, SDK, SYSTEM, Peer, assert_paired, check_receipt, output,
    tool_results, verify_trace, wire,
)


LONE_PROMPT = "Read data.txt once and report the two numbers it contains."
LONE_FACTS = ("ALPHA=9247", "OMEGA=552")
LONE_FILE = LONE_FACTS[0] + "\n" + "owned padding text · " * 450 + "\n" + LONE_FACTS[1]
HISTORY_FACTS = ("ALPHA=6517", "BRAVO=3182")
OLD_TURNS = [fact + "\n" + f"owned earlier message {i} " * 370 for i, fact in enumerate(HISTORY_FACTS)]
HISTORY_PROMPT = "Report the ALPHA and BRAVO facts from the earlier directions."
OVERFLOW = dict(error=dict(code="context_length_exceeded", message=ERROR_DETAIL))


class FallbackPeer(Peer):
    def response(self, request, size):
        assert request["model"] == "owned-fallback" and request["enable_thinking"] is False
        messages = request["messages"]
        assert_paired(messages)
        peer = self.server
        index = len(peer.requests)
        content = messages[-1].get("content")
        if isinstance(content, str) and content.startswith(CHECKPOINT):
            assert not request.get("tools") and size < peer.overflow_size
            return self.summary(messages, size, index)
        user = [row["content"] for row in messages if row["role"] == "user"]
        system = [row for row in messages if row["role"] == "system"]
        assert any(SYSTEM in row["content"] for row in system)
        if peer.mode == "lone":
            assert user == [LONE_PROMPT] and request.get("tools")
            if index == 1:
                call = dict(type="function", id="owned-lone", function=dict(
                    name="read_file", arguments=json.dumps(dict(path="data.txt"))))
                return 200, "read", output(dict(content=None, tool_calls=[call]), index, "tool_calls")
            if index == 2:
                (call, raw), = tool_results(messages)
                assert call == "owned-lone"
                check_receipt("data.txt", LONE_FILE, raw)
                peer.original = raw
                peer.overflow_size, peer.system = size, system
                return 400, "overflow", OVERFLOW
            (call, reduced), = tool_results(messages)
            assert call == "owned-lone" and reduced.startswith("Derived summary of earlier tool receipts in this turn.")
            assert all(fact in reduced for fact in LONE_FACTS)
            assert reduced != peer.original and system == peer.system and size < peer.overflow_size
            assert peer.accepted_until == len(peer.original.encode())
            return 200, "final", output(dict(content=", ".join(LONE_FACTS)), index)

        assert not request.get("tools") and not tool_results(messages)
        if index <= len(OLD_TURNS):
            assert user == OLD_TURNS[:index]
            return 200, "seed", output(dict(content=f"Recorded direction {index}."), index)
        if index == len(OLD_TURNS) + 1:
            assert user == OLD_TURNS + [HISTORY_PROMPT]
            peer.overflow_size, peer.system = size, system
            return 400, "overflow", OVERFLOW
        assert user == [HISTORY_PROMPT] and system == peer.system and size < peer.overflow_size
        summary = [row["content"] for row in messages if row["role"] == "assistant"]
        assert any(text.startswith("Derived summary of earlier completed turns.") for text in summary)
        assert all(fact in " ".join(summary) for fact in HISTORY_FACTS)
        assert all(prior not in " ".join(summary) for prior in OLD_TURNS)
        return 200, "final", output(dict(content=", ".join(HISTORY_FACTS)), index)

    def summary(self, messages, size, index):
        peer = self.server
        if peer.mode == "lone":
            (call, content), = tool_results(messages)
            assert call == "owned-lone"
            header, fragment = content.split("\n", 1)
            match = re.fullmatch(r"Tool result fragment bytes \[(\d+),(\d+)\) of (\d+)\.", header)
            assert match, header
            start, end, total = map(int, match.groups())
            original = peer.original.encode()
            assert total == len(original) and original[start:end] == fragment.encode()
            # The producer already bounds fragments smaller than the complete
            # result, so the peer's ceiling must exercise rejection below that.
            if size > 4500:
                return 400, "auxiliary-overflow", OVERFLOW
            assert start == peer.accepted_until
            peer.accepted_until = end
            facts = [fact for fact in LONE_FACTS if fact in fragment]
        else:
            user = [row["content"] for row in messages[:-1] if row["role"] == "user"]
            assert user and all(text in OLD_TURNS for text in user)
            facts = [fact for fact in HISTORY_FACTS if any(fact in text for text in user)]
            assert facts
        summary = "Observed " + ", ".join(facts) if facts else "No additional requested facts in this fragment."
        return 200, "summary", output(dict(content=summary), index)


def run(sdk, root, mode):
    state, work = root / mode / "state", root / mode / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    target = work / "data.txt"
    target.write_text(LONE_FILE)
    target.chmod(0o444)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), FallbackPeer) as peer:
        peer.mode, peer.requests, peer.errors, peer.accepted_until = mode, [], [], 0
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned fallback", os.fsencode(work))
                config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-fallback",
                                   protocol="chat", stream=False, enable_thinking=False, system_prompt=SYSTEM,
                                   max_tokens=128, desktop_tools="readOnly" if mode == "lone" else "noTools"))
                inputs = [LONE_PROMPT] if mode == "lone" else [*OLD_TURNS, HISTORY_PROMPT]
                for text in inputs:
                    result = sdk.take(sdk.lib.dc_run_with_secret(store, b"owned", config, text.encode(), None, SECRET))
                    assert not peer.errors, peer.errors
                    assert result["status"] == "completed", result
            finally:
                sdk.lib.dc_close(store)
            expected = ", ".join(LONE_FACTS if mode == "lone" else HISTORY_FACTS)
            assert result["text"] == expected and ERROR_DETAIL not in json.dumps(result)
            phases = [row["phase"] for row in peer.requests]
            if mode == "lone":
                assert phases[:3] == ["read", "overflow", "auxiliary-overflow"], phases
                assert len(phases[3:-1]) >= 2 and all(phase == "summary" for phase in phases[3:-1]), phases
                verify_trace(sdk, state, peer.requests, "completed")
            else:
                assert phases[:3] == ["seed", "seed", "overflow"], phases
                assert phases[3:-1] and all(phase == "summary" for phase in phases[3:-1]), phases
            assert phases[-1] == "final"
            with closing(sqlite3.connect(state / "conversations.sqlite")) as db:
                state_json, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
                receipts = db.execute("SELECT call_id,stage,outcome,result FROM tool_records").fetchall()
                runs = db.execute("SELECT status FROM run_records").fetchall()
            messages = json.loads(state_json)["messages"]
            assert_paired(messages)
            assert [row["content"] for row in messages if row["role"] == "user"] == inputs
            assert runs == [("completed",)] * len(inputs) and messages[-1]["content"] == expected
            if mode == "lone":
                assert receipts == [("owned-lone", "committed", "completed", peer.original)]
                assert tool_results(messages) == [("owned-lone", peer.original)]
            else:
                assert not receipts and not tool_results(messages)
            assert target.read_text() == LONE_FILE
            print(json.dumps(dict(case=mode, requests=phases, bytes=[row["bytes"] for row in peer.requests],
                                  receipts=len(receipts), status=result["status"])), flush=True)
        finally:
            peer.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    for name, sig in (
        ("dc_run_with_secret", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p, C.c_char_p]),
        ("dc_read_trajectory", [C.c_char_p, C.c_char_p]),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = sig, C.c_void_p
    with tempfile.TemporaryDirectory(prefix="context-fallbacks-", dir=args.scratch) as folder:
        for mode in ("lone", "history"):
            run(sdk, Path(folder), mode)
    print("PASS earlier turns and bounded alternating rejection/acceptance of single receipt fragments")


if __name__ == "__main__":
    main()
