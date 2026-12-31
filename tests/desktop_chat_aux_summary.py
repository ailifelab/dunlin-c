"""Exercise nonstream Chat summary faults with an otherwise SSE Desktop turn."""
import argparse
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import tempfile
import threading
import time
import traceback

from desktop_context_summary_timeout import SMALLER_LIMIT, TimeoutPeer, chunk, completion_stream, deadline_segments
from desktop_provider_context_recovery import (
    ANSWER, CHECKPOINT, FILES, OUTPUT_LIMIT_DETAIL, PROMPT, SECRET, SDK, SYSTEM,
    assert_paired, output, receipt_state, tool_results, verify_trace, wire,
)


AUX_PARTIAL = "OWNED_AUX_PARTIAL_MUST_STAY_OUT_OF_CHAT"
MAIN_DRAFT = "OWNED_MAIN_DRAFT_MUST_NOT_BE_COMMITTED"
TIMEOUTS = {"request-timeout": (600, 8000), "task-deadline": (5000, 1500)}
CASES = ("summary-length", *TIMEOUTS, "main-length")
FAULT_ERRORS = {
    "summary-length": OUTPUT_LIMIT_DETAIL,
    "request-timeout": "model request timed out",
    "task-deadline": "model request cancelled",
}
EVENT = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)


class Hooks(C.Structure):
    _fields_ = [("user", C.c_void_p), ("event", EVENT), ("approve", C.c_void_p), ("cancelled", C.c_void_p)]


class ChatPeer(TimeoutPeer):
    def do_POST(self):
        peer = self.server
        try:
            assert self.path == "/v1/chat/completions"
            assert self.headers["Authorization"] == "Bearer " + SECRET.decode()
            body = self.rfile.read(int(self.headers["Content-Length"]))
            timing = dict(received=time.monotonic())
            request = json.loads(body)
            messages = request["messages"]
            last = messages[-1].get("content")
            auxiliary = isinstance(last, str) and last.startswith(CHECKPOINT)
            assert request["stream"] is (not auxiliary), (auxiliary, request.get("stream"))
            assert request["model"] == "owned-context" and request["enable_thinking"] is False
            assert AUX_PARTIAL not in json.dumps(messages)
            if auxiliary:
                assert not request.get("tool_choice")
                quote = "Original task for reference only. Do not answer it.\n"
                assert messages[0]["role"] == "user" and messages[0]["content"].startswith(quote)
                assert json.loads(messages[0]["content"][len(quote):]) == PROMPT

            # The archived peer checks exact receipts, contiguous byte coverage of
            # accepted summaries, and the final projection. Its base expects False.
            # 记录完整阶段后再允许主线程取样，网络等待必须在锁外。
            with peer.record_lock:
                peer.requests.append({})
                index = len(peer.requests)
                if peer.case == "main-length" and index > len(FILES) + 1:
                    assert index == len(FILES) + 2 and not request.get("tools")
                    assert_paired(messages)
                    assert tool_results(messages) == peer.full_receipts
                    assert MAIN_DRAFT in json.dumps(messages)
                    status, phase = 200, "main-continuation"
                    payload = output(dict(content=MAIN_DRAFT), index, "length")
                else:
                    status, phase, payload = self.response(dict(request, stream=False), len(body))
                stalled = False
                if peer.case == "main-length" and phase == "overflow":
                    status, phase = 200, "main-length"
                    payload = output(dict(content=MAIN_DRAFT), index, "length")
                elif phase == "summary" and len(body) > SMALLER_LIMIT:
                    if peer.case == "summary-length":
                        phase, payload = "summary-length", output(dict(content=AUX_PARTIAL), index, "length")
                    else:
                        assert peer.case in TIMEOUTS, peer.case
                        phase, stalled = "summary-timeout", True

                sse = status == 200 and request["stream"]
                if phase in ("main-length", "main-continuation"):
                    # The archived SSE length control provides no usage frame.
                    choice, = payload["choices"]
                    response = (
                        chunk(dict(index=0, delta=choice["message"], finish_reason=None))
                        + chunk(dict(index=0, delta={}, finish_reason="length"))
                        + b"data: [DONE]\n\n"
                    )
                    del payload["usage"]
                else:
                    response = completion_stream(payload) if sse else wire(payload)
                if stalled:
                    # Advertise a complete JSON body, send a prefix containing the
                    # marker, and keep the connection open until the turn returns.
                    response = wire(output(dict(content=AUX_PARTIAL), index))
                    prefix = response[:response.index(AUX_PARTIAL.encode()) + len(AUX_PARTIAL)]
                timing["ready"] = time.monotonic()
                peer.requests[-1] = dict(phase=phase, status=status, bytes=len(body), timing=timing,
                                         stream=request["stream"], usage=None if stalled else payload.get("usage"))
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(500)
            return

        self.send_response(status)
        self.send_header("Content-Type", "text/event-stream" if sse else "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        if stalled:
            self.wfile.write(prefix)
            self.wfile.flush()
            with peer.record_lock:
                timing["prefix"] = time.monotonic()
            peer.sent_prefix.set()
            peer.release.wait(12)
        else:
            self.wfile.write(response)
            with peer.record_lock:
                timing["sent"] = time.monotonic()


def run(sdk, base, case):
    state, work = base / case / "state", base / case / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for name, text in FILES.items():
        source = work / name
        source.write_text(text)
        source.chmod(0o444)

    live_events = []

    @EVENT
    def record_event(_, kind, data):
        live_events.append((kind, data))

    hooks = Hooks(None, record_event, None, None)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), ChatPeer) as peer:
        peer.record_lock = threading.Lock()
        peer.case, peer.mode = case, "recover"
        peer.requests, peer.errors, peer.full_receipts, peer.covered = [], [], [], {}
        peer.release = threading.Event()
        peer.sent_prefix = threading.Event()
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            request_ms, task_ms = TIMEOUTS.get(case, (6000, 8000))
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Chat auxiliary summary", os.fsencode(work))
                config = wire(dict(
                    base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                    protocol="chat", stream=True, desktop_tools="readOnly", max_tokens=128,
                    system_prompt=SYSTEM, enable_thinking=False, timeout_ms=request_ms, task_timeout_ms=task_ms,
                ))
                started = time.monotonic()
                raw = sdk.lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), C.byref(hooks), SECRET)
                returned = time.monotonic()
                result = sdk.take(raw)
                elapsed_ms = round((time.monotonic() - started) * 1000)
            finally:
                peer.release.set()
                sdk.lib.dc_close(store)

            with peer.record_lock:
                assert not peer.errors, peer.errors
                assert all("phase" in row for row in peer.requests), peer.requests
                phases = [row["phase"] for row in peer.requests]
            fault = "summary-timeout" if case in TIMEOUTS else case
            print(json.dumps(dict(case=case, phases=phases, bytes=[row["bytes"] for row in peer.requests],
                                  stream=[row["stream"] for row in peer.requests], status=result["status"],
                                  elapsedMs=elapsed_ms, requestMs=request_ms, taskMs=task_ms,
                                  segments=deadline_segments(sdk, state, peer, started, returned, phases)
                                  if case in TIMEOUTS else None)), flush=True)
            if case == "main-length":
                assert phases == ["read"] * 4 + [fault, "main-continuation"], phases
                assert (result["status"], result["text"], result.get("budgetKind")) == (
                    "budget", OUTPUT_LIMIT_DETAIL, "model_output"), result
            else:
                assert phases[:6] == ["read"] * 4 + ["overflow", fault], phases
                assert phases.count(fault) == 1 and peer.requests[5]["bytes"] > SMALLER_LIMIT, phases
                if case == "task-deadline":
                    assert len(phases) == 6 and result["status"] == "timeout", (phases, result)
                    assert task_ms * .8 <= elapsed_ms < request_ms, elapsed_ms
                else:
                    assert phases[-1] == "final" and phases[6:-1], phases
                    assert set(phases[6:-1]) == {"summary"}, phases
                    assert all(row["bytes"] <= SMALLER_LIMIT for row in peer.requests[6:-1])
                    assert (result["status"], result["text"]) == ("completed", ANSWER), result
                    if case == "request-timeout":
                        assert elapsed_ms < task_ms, elapsed_ms
            if case in TIMEOUTS:
                assert peer.sent_prefix.is_set()

            original = receipt_state(state, peer.full_receipts, peer.mode)
            events = verify_trace(sdk, state, peer.requests, result["status"], no_retry=True)
            ends = [row["body"] for row in events if row["kind"] == "context.model.end"]
            if case == "main-length":
                assert not ends and MAIN_DRAFT not in original[0] and MAIN_DRAFT not in json.dumps(result)
            else:
                failed, *smaller = ends
                assert failed["accepted"] is False and failed["error"] == FAULT_ERRORS[case], failed
                assert all(AUX_PARTIAL.encode() not in (data or b"") for _, data in live_events)
                assert len(smaller) == phases.count("summary") and all(row["accepted"] is True for row in smaller)
                if case == "request-timeout":
                    metrics = next(row["body"] for row in events if row["kind"] == "context.model.metrics")
                    assert metrics["elapsed_ms"] >= request_ms * .8, metrics
            assert AUX_PARTIAL not in original[0] and AUX_PARTIAL not in json.dumps([result, events])

            request_count = len(peer.requests)
            reopened = sdk.lib.dc_open(os.fsencode(state))
            assert reopened
            sdk.lib.dc_close(reopened)
            assert receipt_state(state, peer.full_receipts, peer.mode) == original
            assert len(peer.requests) == request_count
            assert {item.name: item.read_text() for item in work.iterdir()} == FILES
        finally:
            peer.release.set()
            peer.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    pointer, string = C.c_void_p, C.c_char_p
    sdk.lib.dc_run_with_secret.argtypes = [pointer, string, string, string, pointer, string]
    sdk.lib.dc_run_with_secret.restype = pointer
    sdk.lib.dc_read_trajectory.argtypes = [string, string]
    sdk.lib.dc_read_trajectory.restype = pointer
    with tempfile.TemporaryDirectory(prefix="chat-aux-summary-", dir=args.scratch.resolve()) as folder:
        for case in CASES:
            run(sdk, Path(folder), case)
    print("PASS Chat auxiliary length, request timeout, turn deadline and main SSE output limit")


if __name__ == "__main__":
    main()
