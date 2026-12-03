"""Check that overflow recovery preserves settled receipt facts on macOS.

Pass an existing Desktop C SDK dylib and an isolated --scratch directory,
with HOME and TMPDIR set to isolated directories. The scripted loopback peer
runs a complete-summary control and repeats it with REFERENCE=203 omitted.
It checks the exact source-backed records and a fail-closed overflow case.
"""
import argparse
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import threading
from unittest.mock import patch

from desktop_provider_context_recovery import (
    ANSWER, CHECKPOINT, ERROR_DETAIL, FILES, FINAL_FACT, PROMPT, SECRET, SOURCE_FACTS,
    SYSTEM, Peer, SDK, assert_paired, output, receipt_state, tool_results, verify_trace, wire,
)


REFERENCE = SOURCE_FACTS[-1]
NUMBERED_READ = "data-3.txt"
NUMERIC_STRINGS = ('Build_002 = "00027" ', "Signed_Field = -008")
OUTSIDE_SYNTAX = ("free text=12", "decimal=3.14", "colon:17", "A" * 33 + "=2", "long=" + "1" * 92)


def contains_fact(text, fact):
    label, value = fact.split("=")
    return re.search(rf'\b{label}"?\s*[:=]\s*"?{value}(?![\w.])', text) is not None


class FidelityPeer(Peer):
    def response(self, request, size):
        peer = self.server
        messages = request["messages"]
        last = messages[-1].get("content")
        index = len(peer.requests)
        if index <= len(FILES) + 1:
            return super().response(request, size)
        if isinstance(last, str) and last.startswith(CHECKPOINT):
            status, phase, payload = super().response(request, size)
            receipts = tool_results(messages)
            source = "\n".join(raw for _, raw in receipts)
            facts = [fact for fact in SOURCE_FACTS if contains_fact(source, fact)]
            assert facts and FINAL_FACT not in source, facts
            message = payload["choices"][0]["message"]
            returned = [fact for fact in facts if fact != REFERENCE or not peer.omit_reference]
            message["content"] = (
                "Observed facts: " + ", ".join(returned) if returned else "No further requested fields."
            )
            peer.summaries.append(dict(request=index, bytes=size, max_tokens=request["max_tokens"],
                                       receipt_ids=[call for call, _ in receipts],
                                       source_facts=facts, returned_text=message["content"]))
            return status, phase, payload

        assert peer.continuation is None, "recovery sent more than one main continuation"
        assert request["model"] == "owned-context" and not request["stream"]
        assert request["enable_thinking"] is False and request.get("tools")
        assert_paired(messages)
        assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
        assert [row for row in messages if row["role"] == "system"] == peer.original_system
        receipts = tool_results(messages)
        assert receipts and receipts[-1] == peer.full_receipts[-1]
        assert size < peer.overflow_size
        text = "\n".join(row["content"] for row in messages
                         if row["role"] in ("assistant", "tool") and isinstance(row.get("content"), str))
        derived = [row["content"] for row in messages if
                   (row.get("content") or "").startswith("Derived summary of earlier tool receipts")]
        observations = [
            entry for value in derived for entry in json.loads(value.split("\n", 2)[2])
            if isinstance(entry, dict)
        ]
        peer.continuation = dict(
            request=index, bytes=size, receipt_ids=[call for call, _ in receipts],
            missing_facts=[fact for fact in (*SOURCE_FACTS, FINAL_FACT) if not contains_fact(text, fact)],
            derived_text=derived, observations=observations,
        )
        # Let the run settle even when the projection is lossy, so the test
        # can independently verify the original receipts and cold reopen.
        return 200, "final", output(dict(content=ANSWER), index)


def run(sdk, root, case):
    omit_reference = case != "complete-summary"
    state, work = root / "state", root / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for path, content in FILES.items():
        target = work / path
        target.write_text(content, encoding="utf-8")
        target.chmod(0o444)

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), FidelityPeer) as peer:
        peer.mode, peer.omit_reference = "recover", omit_reference
        peer.requests, peer.errors, peer.full_receipts, peer.summaries = [], [], [], []
        peer.summarized_facts, peer.continuation = set(), None
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned receipt fidelity", os.fsencode(work))
                config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                                   protocol="chat", stream=False, desktop_tools="readOnly",
                                   max_tokens=128, system_prompt=SYSTEM, enable_thinking=False,
                                   task_timeout_ms=12_000))
                result = sdk.take(sdk.lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, SECRET))
            finally:
                sdk.lib.dc_close(store)
            assert not peer.errors, peer.errors
            phases = [row["phase"] for row in peer.requests]
            assert phases[:5] == ["read"] * 4 + ["overflow"], phases
            assert phases[5:] == ["summary"] * len(peer.summaries) + (["final"] if peer.continuation else []), phases
            assert any(REFERENCE in row["source_facts"] for row in peer.summaries), peer.summaries
            assert all(contains_fact(row["returned_text"], REFERENCE) ==
                       (REFERENCE in row["source_facts"] and not omit_reference) for row in peer.summaries)

            original = receipt_state(state, peer.full_receipts, peer.mode)
            request_count = len(peer.requests)
            cold_store = sdk.lib.dc_open(os.fsencode(state))
            assert cold_store
            sdk.lib.dc_close(cold_store)
            assert receipt_state(state, peer.full_receipts, peer.mode) == original
            assert len(peer.requests) == request_count and not peer.errors
            assert {item.name: item.read_text(encoding="utf-8") for item in work.iterdir()} == FILES
            assert ERROR_DETAIL not in json.dumps(result) and ERROR_DETAIL not in original[0]
            verify_trace(sdk, state, peer.requests, result["status"], no_retry=True)
            print(json.dumps(dict(
                case=case, status=result["status"], detail=result["text"],
                phases=phases, request_bytes=[row["bytes"] for row in peer.requests],
                summaries=peer.summaries, continuation=peer.continuation, cold_reopen_requests=0,
                committed_receipts=[dict(id=call, sha256=hashlib.sha256(raw.encode()).hexdigest())
                                    for call, raw in peer.full_receipts],
            ), sort_keys=True), flush=True)
            if case == "evidence-overflow":
                assert peer.continuation is None and result["status"] == "budget", result
                return
            assert peer.continuation is not None, result
            assert not peer.continuation["missing_facts"], (
                "settled facts missing from next main wire", peer.continuation["missing_facts"])
            expected = []
            for index, (path, fact) in enumerate(zip(FILES, SOURCE_FACTS), 1):
                fields = (fact, *NUMERIC_STRINGS) if path == NUMBERED_READ else (fact,)
                expected.append(dict(path=path, toolCallId=f"owned-read-{index}", numberedReadObservations=[
                    dict(number=number, text=field) for number, field in enumerate(fields, 1)
                ]))
            assert peer.continuation["observations"] == expected, peer.continuation["observations"]
            envelope, = peer.continuation["derived_text"]
            heading = envelope.split("\n", 1)[0]
            assert "numberedReadObservations contain exact original lines" in heading, heading
            assert "contradicts auxiliary summary text, use the original line" in heading, heading
            assert result["status"] == "completed" and result["text"] == ANSWER, result
        finally:
            peer.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    args = parser.parse_args()
    if sys.platform != "darwin" or not __debug__:
        parser.error("run on macOS with assertions enabled")
    sdk = SDK(args.sdk)
    for name, signature in (
        ("dc_run_with_secret", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p, C.c_char_p]),
        ("dc_read_trajectory", [C.c_char_p, C.c_char_p]),
    ):
        function = getattr(sdk.lib, name)
        function.argtypes, function.restype = signature, C.c_void_p
    with tempfile.TemporaryDirectory(prefix="provider-receipt-fidelity-", dir=args.scratch) as folder:
        first_line, padding = FILES[NUMBERED_READ].split("\n", 1)
        text = "\n".join((first_line, *NUMERIC_STRINGS, *OUTSIDE_SYNTAX, padding))
        # Use the parent fixture's real read calls and receipt checks with
        # alternate file contents. Only these synthetic inputs vary by case.
        with patch.dict(FILES, {NUMBERED_READ: text}):
            for case in ("complete-summary", "omit-reference"):
                run(sdk, Path(folder) / case, case)
        many_fields = "\n".join(f"FIELD_{index:03d}={index:06d}" for index in range(140))
        with patch.dict(FILES, {NUMBERED_READ: f"{first_line}\n{many_fields}\n{padding}"}):
            run(sdk, Path(folder) / "evidence-overflow", "evidence-overflow")
    print("PASS bounded numbered-read evidence with complete and incomplete summaries")


if __name__ == "__main__":
    main()
