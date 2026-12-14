"""Distinguish an unfinished summary stream from the full turn deadline."""
import argparse
import ctypes as C
import http.server
import json
import os
import sys
from pathlib import Path
import re
import tempfile
import threading
import time
import traceback

from desktop_provider_context_recovery import (
    ANSWER, CHECKPOINT, FILES, PROMPT, SECRET, SDK, SOURCE_FACTS, SYSTEM, Peer,
    assert_paired, output, receipt_state, tool_results, verify_trace, wire,
)


PARTIAL = "UNFINISHED_AUXILIARY_SSE_MUST_NOT_ENTER_CHAT"
SMALLER_LIMIT = 16000


def chunk(choice=None, usage=None):
    body = dict(choices=[choice] if choice is not None else [])
    if usage is not None:
        body["usage"] = usage
    return b"data: " + wire(body) + b"\n\n"


def completion_stream(payload):
    choice, = payload["choices"]
    delta = dict(choice["message"])
    if delta.get("tool_calls"):
        delta["tool_calls"] = [dict(row, index=i) for i, row in enumerate(delta["tool_calls"])]
        del delta["content"]
    return (
        chunk(dict(index=0, delta=delta, finish_reason=None))
        + chunk(dict(index=0, delta={}, finish_reason=choice["finish_reason"]))
        + chunk(usage=payload["usage"])
        + b"data: [DONE]\n\n"
    )


class TimeoutPeer(Peer):
    def response(self, request, size):
        peer = self.server
        messages = request["messages"]
        last = messages[-1].get("content")
        if not (isinstance(last, str) and last.startswith(CHECKPOINT)):
            code, stage, result = super().response(request, size)
            if stage == "final":
                assert peer.covered == {call: len(raw.encode()) for call, raw in peer.full_receipts[:-1]}
            return code, stage, result

        assert_paired(messages)
        assert not request.get("tools") and 0 < request["max_tokens"] < 4096
        prior = {call: raw.encode() for call, raw in peer.full_receipts[:-1]}
        fragments = []
        for call, content in tool_results(messages):
            raw = prior[call]
            if content.encode() == raw:
                start, end = 0, len(raw)
                fragment = content
            else:
                header, fragment = content.split("\n", 1)
                match = re.fullmatch(r"Tool result fragment bytes \[(\d+),(\d+)\) of (\d+)\.", header)
                assert match, header
                start, end, total = map(int, match.groups())
                assert 0 <= start < end <= total == len(raw), header
                assert raw[start:end] == fragment.encode()
            if size <= SMALLER_LIMIT:
                assert start == peer.covered.get(call, 0)
                peer.covered[call] = end
            fragments.append(fragment)
        assert fragments and size < peer.overflow_size
        facts = [fact for fact in SOURCE_FACTS if any(fact in text for text in fragments)]
        summary = "Observed facts: " + ", ".join(facts) if facts else "No additional requested fact here."
        return 200, "summary", output(dict(content=summary), len(peer.requests))

    def do_POST(self):
        peer = self.server
        try:
            assert self.path == "/v1/chat/completions"
            assert self.headers["Authorization"] == "Bearer " + SECRET.decode()
            body = self.rfile.read(int(self.headers["Content-Length"]))
            request = json.loads(body)
            # Native no-tool auxiliary requests have required completed JSON
            # text since the existing summarize() policy. Main turns still stream.
            native_summary = sys.platform == "darwin" and str(request["messages"][-1].get("content", "")).startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:")
            assert request["stream"] is (not native_summary)
            peer.requests.append({})
            # Reuse the same read and projection assertions; response framing
            # is streamed independently in this fixture.
            status, stage, payload = self.response(dict(request, stream=False), len(body))
            stalled = stage == "summary" and len(body) > SMALLER_LIMIT
            if stalled:
                stage = "summary-timeout"
            peer.requests[-1] = dict(
                phase=stage, status=status, bytes=len(body), usage=None if stalled else payload.get("usage"))
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(500)
            return
        response = (
            (b'{"choices":[{"message":{"content":"' + PARTIAL.encode()) if stalled and native_summary
            else chunk(dict(index=0, delta=dict(role="assistant", content=PARTIAL), finish_reason=None)) if stalled
            else wire(payload) if native_summary or status != 200 else completion_stream(payload)
        )
        self.send_response(status)
        self.send_header("Content-Type", "text/event-stream" if status == 200 and not native_summary else "application/json")
        if not stalled:
            self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        try:
            self.wfile.write(response)
            self.wfile.flush()
            if stalled:
                peer.release.wait(12)
        except (BrokenPipeError, ConnectionResetError):
            assert stalled


def run(sdk, base, case, before):
    root = base / case
    state, work = root / "state", root / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in FILES.items():
        item = work / path
        item.write_text(text)
        item.chmod(0o444)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), TimeoutPeer) as peer:
        peer.mode, peer.requests, peer.errors = "recover", [], []
        peer.summarized_facts, peer.full_receipts = set(), []
        peer.covered = {}
        peer.release = threading.Event()
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned stream timeout", os.fsencode(work))
                model_ms, task_ms = (600, 8000) if case == "request" else (5000, 1500)
                config = wire(dict(
                    base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                    protocol="chat", stream=True, desktop_tools="readOnly", max_tokens=128,
                    system_prompt=SYSTEM, enable_thinking=False, timeout_ms=model_ms, task_timeout_ms=task_ms,
                ))
                started = time.monotonic()
                result = sdk.take(sdk.lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, SECRET))
                elapsed_ms = round((time.monotonic() - started) * 1000)
            finally:
                sdk.lib.dc_close(store)
                peer.release.set()
            assert not peer.errors, peer.errors
            phases = [row["phase"] for row in peer.requests]
            print(json.dumps(dict(case=case, phases=phases, bytes=[row["bytes"] for row in peer.requests],
                                  status=result["status"], elapsedMs=elapsed_ms,
                                  requestMs=model_ms, taskMs=task_ms)), flush=True)
            assert phases[:6] == ["read"] * 4 + ["overflow", "summary-timeout"], phases
            assert phases.count("summary-timeout") == 1, phases
            if before or case == "task":
                assert result["status"] == "timeout" and len(phases) == 6, (result, phases)
            else:
                assert result["status"] == "completed" and result["text"] == ANSWER, result
                assert phases[-1] == "final" and phases[6:-1] and all(p == "summary" for p in phases[6:-1]), phases
                assert all(row["bytes"] <= SMALLER_LIMIT for row in peer.requests[6:-1])
            assert elapsed_ms >= min(model_ms, task_ms) * .8
            receipt = receipt_state(state, peer.full_receipts, "recover") if sys.platform == "darwin" else receipt_state(state, peer.full_receipts)
            assert PARTIAL not in receipt[0] and PARTIAL not in json.dumps(result)
            verify_trace(sdk, state, peer.requests, result["status"])
            assert {item.name: item.read_text() for item in work.iterdir()} == FILES
        finally:
            peer.release.set()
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
    with tempfile.TemporaryDirectory(prefix="context-summary-timeout-", dir=args.scratch) as folder:
        for case in ("request", "task"):
            run(sdk, Path(folder), case, args.expect_before)


if __name__ == "__main__":
    main()
