"""Recover a truncated auxiliary summary while keeping main reply length terminal."""
import argparse
import ctypes as C
import http.server
import json
import os
import sys
from pathlib import Path
import tempfile
import threading
import traceback

from desktop_context_summary_timeout import SMALLER_LIMIT, TimeoutPeer, chunk, completion_stream
from desktop_provider_context_recovery import (
    ANSWER, FILES, PROMPT, SECRET, SDK, SYSTEM, receipt_state, verify_trace, wire,
)


PARTIAL = "OWNED_LENGTH_TERMINATED_TEXT_MUST_NOT_ENTER_CHAT"


def truncated_stream():
    return (
        chunk(dict(index=0, delta=dict(role="assistant", content=PARTIAL), finish_reason=None))
        + chunk(dict(index=0, delta={}, finish_reason="length"))
        + b"data: [DONE]\n\n"
    )


class LengthPeer(TimeoutPeer):
    def do_POST(self):
        peer = self.server
        try:
            assert self.path == "/v1/chat/completions"
            assert self.headers["Authorization"] == "Bearer " + SECRET.decode()
            request_bytes = self.rfile.read(int(self.headers["Content-Length"]))
            request = json.loads(request_bytes)
            native_summary = sys.platform == "darwin" and str(request["messages"][-1].get("content", "")).startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:")
            assert request["stream"] is (not native_summary)
            # The current macOS output-continuation contract retains one
            # unfinished draft in a request-only prefix. It must never be
            # published or trigger another tool. Prove the exact bounded
            # no-progress continuation, rather than the obsolete no-request rule.
            continuation = sys.platform == "darwin" and peer.case == "ordinary" and PARTIAL in json.dumps(request["messages"])
            if continuation:
                assert not request.get("tools") and not request.get("tool_choice")
                assert request["messages"][:-2] == peer.main_length_messages
                assert request["messages"][-2] == dict(role="assistant", content=PARTIAL)
                assert request["messages"][-1]["role"] == "user"
                assert request["messages"][-1]["content"].startswith("Continue the preceding assistant answer")
                assert not any(r["phase"] == "main-no-progress" for r in peer.requests)
                peer.requests.append(dict(phase="main-no-progress",status=200,bytes=len(request_bytes),usage=None))
                response=truncated_stream()
                self.send_response(200);self.send_header("Content-Type","text/event-stream")
                self.send_header("Content-Length",str(len(response)));self.end_headers();self.wfile.write(response)
                return
            assert PARTIAL not in json.dumps(request["messages"])
            peer.requests.append({})
            status, stage, payload = self.response(dict(request, stream=False), len(request_bytes))
            if peer.case == "ordinary" and stage == "overflow":
                status, stage = 200, "main-length"
                if sys.platform == "darwin":peer.main_length_messages = request["messages"]
            elif stage == "summary" and len(request_bytes) > SMALLER_LIMIT:
                stage = "summary-length"
            truncated = stage in ("main-length", "summary-length")
            peer.requests[-1] = dict(
                phase=stage, status=status, bytes=len(request_bytes), usage=None if truncated else payload.get("usage"))
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(500)
            return
        if truncated and native_summary:
            # Same finish=length contract, correct nonstream framing; no usage
            # was observed for the rejected auxiliary response.
            short = dict(choices=[dict(index=0, message=dict(role="assistant", content=PARTIAL), finish_reason="length")])
            response = wire(short)
        else:
            response = truncated_stream() if truncated else wire(payload) if native_summary or status != 200 else completion_stream(payload)
        self.send_response(status)
        self.send_header("Content-Type", "text/event-stream" if status == 200 and not native_summary else "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        try:
            self.wfile.write(response)
        except (BrokenPipeError, ConnectionResetError):
            assert truncated


def assert_no_partial_trace(sdk, state):
    def trace(op, **fields):
        raw = sdk.lib.dc_read_trajectory(os.fsencode(state), wire(dict(op=op, chat="owned", **fields)))
        reply = sdk.take(raw)
        assert reply["ok"], reply
        return reply["data"]

    segment, = trace("trace.segments")["items"]
    assert PARTIAL not in json.dumps(trace("trace.export", segment=segment["id"]))


def run(sdk, base, case, before):
    state, work = base / case / "state", base / case / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in FILES.items():
        item = work / path
        item.write_text(text)
        item.chmod(0o444)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), LengthPeer) as peer:
        peer.case, peer.mode, peer.requests, peer.errors = case, "recover", [], []
        peer.summarized_facts, peer.full_receipts, peer.covered = set(), [], {}
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned summary length", os.fsencode(work))
                config = wire(dict(
                    base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                    protocol="chat", stream=True, desktop_tools="readOnly", max_tokens=128,
                    system_prompt=SYSTEM, enable_thinking=False, timeout_ms=6000, task_timeout_ms=8000,
                ))
                result = sdk.take(sdk.lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, SECRET))
            finally:
                sdk.lib.dc_close(store)
            assert not peer.errors, peer.errors
            phases = [row["phase"] for row in peer.requests]
            print(json.dumps(dict(case=case, phases=phases, bytes=[row["bytes"] for row in peer.requests],
                                  status=result["status"], text=result["text"])), flush=True)
            if case == "ordinary":
                expected = ["read"] * 4 + ["main-length"]
                if sys.platform == "darwin":expected += ["main-no-progress"]
                assert phases == expected, phases
                assert result["status"] == "budget" and result["text"] == "model stopped at its token limit", result
            else:
                assert phases[:6] == ["read"] * 4 + ["overflow", "summary-length"], phases
                assert phases.count("summary-length") == 1, phases
                if before:
                    assert result["status"] == "budget" and len(phases) == 6, (result, phases)
                else:
                    assert phases[-1] == "final" and phases[6:-1] and all(p == "summary" for p in phases[6:-1]), phases
                    assert all(row["bytes"] <= SMALLER_LIMIT for row in peer.requests[6:-1])
                    assert result["status"] == "completed" and result["text"] == ANSWER, result
            original = receipt_state(state, peer.full_receipts, "recover") if sys.platform == "darwin" else receipt_state(state, peer.full_receipts)
            assert PARTIAL not in original[0] and PARTIAL not in json.dumps(result)
            verify_trace(sdk, state, peer.requests, result["status"])
            if case == "summary":
                assert_no_partial_trace(sdk, state)
            requests = len(peer.requests)
            reopened = sdk.lib.dc_open(os.fsencode(state))
            assert reopened
            sdk.lib.dc_close(reopened)
            reopened_state = receipt_state(state, peer.full_receipts, "recover") if sys.platform == "darwin" else receipt_state(state, peer.full_receipts)
            assert reopened_state == original and len(peer.requests) == requests
            assert {item.name: item.read_text() for item in work.iterdir()} == FILES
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
    for name, signature in (
        ("dc_run_with_secret", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p, C.c_char_p]),
        ("dc_read_trajectory", [C.c_char_p, C.c_char_p]),
    ):
        function = getattr(sdk.lib, name)
        function.argtypes, function.restype = signature, C.c_void_p
    with tempfile.TemporaryDirectory(prefix="context-summary-length-", dir=args.scratch) as folder:
        for case in ("summary", "ordinary"):
            run(sdk, Path(folder), case, args.expect_before)


if __name__ == "__main__":
    main()
