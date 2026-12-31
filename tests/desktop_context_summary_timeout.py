"""区分无工具摘要响应中断与整轮超时，主请求继续使用 SSE。"""
import argparse
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import re
import socketserver
import tempfile
import threading
import time
import traceback

from desktop_provider_context_recovery import (
    ANSWER, CHECKPOINT, FILES, PROMPT, SECRET, SDK, SOURCE_FACTS, SYSTEM, Peer,
    assert_paired, output, receipt_state, tool_results, verify_trace, wire,
)
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks


PARTIAL = "UNFINISHED_AUXILIARY_SSE_MUST_NOT_ENTER_CHAT"
SMALLER_LIMIT = 16000


class ThreadServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    # Python 3.6 没有 ThreadingHTTPServer，悬挂的首个请求必须允许另起连接。
    daemon_threads = True

    def server_activate(self):
        # 仅序列化请求编号与阶段记录，不能在等待网络或挂起摘要时持锁。
        self.record_lock = threading.Lock()
        super().server_activate()


def checkpoint_request(request):
    # 共享 summarize() 依协议选择 JSON，不能根据宿主平台或待测的 stream 标志反推请求类型。
    last = request["messages"][-1]
    summary = isinstance(last.get("content"), str) and last["content"].startswith(CHECKPOINT)
    if summary:
        assert last["role"] == "user" and not request.get("tools") and not request.get("tool_choice")
    return summary


def check_transport(requests):
    expected = [not row["phase"].startswith("summary") for row in requests]
    actual = [row["stream"] for row in requests]
    assert actual == expected, (actual, expected)
    return "".join("S" if stream else "J" for stream in actual)


def deadline_segments(sdk, state, peer, started, returned, phases):
    # 仅记录相对时间。服务端写完并不表示客户端已收齐，更不能推断工具执行。
    with peer.record_lock:
        wire_ms = [{key: round((value - started) * 1000, 3) for key, value in row["timing"].items()}
                   for row in peer.requests]
    data = dict(wireMs=wire_ms, sdkReturnMs=round((returned - started) * 1000, 3))
    if phases[:6] != ["read"] * 4 + ["overflow", "summary-timeout"]:
        # 仅异常停点做额外只读查询。不得让诊断异常覆盖原始断言或计入 SDK 耗时。
        try:
            def read(op, **fields):
                request = wire(dict(op=op, chat="owned", **fields))
                return sdk.take(sdk.lib.dc_read_trajectory(os.fsencode(state), request))["data"]
            segment, = read("trace.segments")["items"]
            trace = read("trace.export", segment=segment["id"])
            data["traceMore"] = trace["more"]
            data["traceMs"] = [[e["ms"], e["kind"], e["attempt"]]
                               for e in sorted(trace["items"], key=lambda e: e["id"])]
        except Exception as error:
            data["traceError"] = type(error).__name__
    return data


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
            timing = dict(received=time.monotonic())
            request = json.loads(body)
            native_summary = checkpoint_request(request)
            assert request["stream"] is (not native_summary)
            with peer.record_lock:
                peer.arrivals.append(round((time.monotonic() - peer.started) * 1000))
                peer.requests.append({})
                # Reuse the same read and projection assertions; response framing
                # is streamed independently in this fixture.
                status, stage, payload = self.response(dict(request, stream=False), len(body))
                stalled = stage == "summary" and len(body) > SMALLER_LIMIT
                if stalled:
                    stage = "summary-timeout"
                peer.requests[-1] = dict(
                    phase=stage, status=status, bytes=len(body), stream=request["stream"],
                    usage=None if stalled else payload.get("usage"), timing=timing)
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(500)
            return
        response = (
            (b'{"choices":[{"message":{"content":"' + PARTIAL.encode()) if stalled and native_summary
            else chunk(dict(index=0, delta=dict(role="assistant", content=PARTIAL), finish_reason=None)) if stalled
            else wire(payload) if native_summary or status != 200 else completion_stream(payload)
        )
        with peer.record_lock:
            timing["ready"] = time.monotonic()
        self.send_response(status)
        self.send_header("Content-Type", "text/event-stream" if status == 200 and not native_summary else "application/json")
        if not stalled:
            self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        try:
            self.wfile.write(response)
            self.wfile.flush()
            with peer.record_lock:
                timing["prefix" if stalled else "sent"] = time.monotonic()
            if stalled:
                peer.stalled.set()
                peer.release.wait(12)
        except (BrokenPipeError, ConnectionResetError):
            assert stalled


def run(sdk, base, case, before, *, delayed_poll=False):
    scenario = case + "-delayed-poll" if delayed_poll else case
    root = base / scenario
    state, work = root / "state", root / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in FILES.items():
        item = work / path
        item.write_text(text)
        item.chmod(0o444)
    with ThreadServer(("127.0.0.1", 0), TimeoutPeer) as peer:
        peer.mode, peer.requests, peer.errors = "recover", [], []
        peer.summarized_facts, peer.full_receipts = set(), []
        peer.covered = {}
        peer.release = threading.Event()
        peer.stalled = threading.Event()
        peer.arrivals = []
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
                polls, approvals = [], []

                def cancelled(_):
                    # 只延迟摘要挂起后的首次轮询，模拟协调端未及时获调度。始终不主动取消。
                    if peer.stalled.is_set() and not polls:
                        polls.append(round((time.monotonic() - started) * 1000))
                        time.sleep(task_ms / 1000 + .35)
                        polls.append(round((time.monotonic() - started) * 1000))
                    return 0

                hooks = Hooks(None, EVENT(), APPROVE(lambda _, name, args: approvals.append(name) or 0),
                              CANCEL(cancelled)) if delayed_poll else None
                peer.started = started = time.monotonic()
                raw = sdk.lib.dc_run_with_secret(
                    store, b"owned", config, PROMPT.encode(), C.byref(hooks) if hooks else None, SECRET)
                returned = time.monotonic()
                result = sdk.take(raw)
                elapsed_ms = round((time.monotonic() - started) * 1000)
            finally:
                sdk.lib.dc_close(store)
                peer.release.set()
            # 总时限可能在服务端生成响应时结束。统计调用耗时后再等当前记录提交。
            with peer.record_lock:
                assert not peer.errors, peer.errors
                assert all("phase" in row for row in peer.requests), peer.requests
                phases = [row["phase"] for row in peer.requests]
            print(json.dumps(dict(case=scenario, phases=phases, bytes=[row["bytes"] for row in peer.requests],
                                  status=result["status"], elapsedMs=elapsed_ms,
                                  arrivedMs=peer.arrivals, delayedPollMs=polls,
                                  requestMs=model_ms, taskMs=task_ms, streamFlags=check_transport(peer.requests),
                                  contract="chat-sse/summary-json/deadline",
                                  segments=deadline_segments(sdk, state, peer, started, returned, phases))), flush=True)
            assert not approvals, approvals
            if delayed_poll:
                assert len(polls) == 2 and polls[0] < task_ms < polls[1], polls
            assert phases[:6] == ["read"] * 4 + ["overflow", "summary-timeout"], phases
            assert phases.count("summary-timeout") == 1, phases
            if before or case == "task":
                assert result["status"] == "timeout" and len(phases) == 6, (result, phases)
            else:
                assert result["status"] == "completed" and result["text"] == ANSWER, result
                assert phases[-1] == "final" and phases[6:-1] and all(p == "summary" for p in phases[6:-1]), phases
                assert all(row["bytes"] <= SMALLER_LIMIT for row in peer.requests[6:-1])
            assert elapsed_ms >= min(model_ms, task_ms) * .8
            receipt = receipt_state(state, peer.full_receipts, "recover")
            assert PARTIAL not in receipt[0] and PARTIAL not in json.dumps(result)
            trace = verify_trace(sdk, state, peer.requests, result["status"])
            assert PARTIAL not in json.dumps(trace)
            count = len(peer.requests)
            reopened = sdk.lib.dc_open(os.fsencode(state))
            assert reopened
            sdk.lib.dc_close(reopened)
            assert receipt_state(state, peer.full_receipts, "recover") == receipt and len(peer.requests) == count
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
        if not args.expect_before:
            run(sdk, Path(folder), "task", False, delayed_poll=True)


if __name__ == "__main__":
    main()
