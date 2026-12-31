"""Exercise provider-overflow recovery through real isolated Desktop reads."""
import argparse
from contextlib import closing
import ctypes as C
import errno
import hashlib
import http.server
import json
import os
from pathlib import Path
import socket
import sqlite3
import sys
import tempfile
import threading
import traceback

from desktop_skill_draft_management import SDK, wire


PROMPT = "Read all four files once and report ALPHA and BRAVO, then the baseline from the last file."
SYSTEM = "Owned fixture instruction: preserve observed numbers and verify exact source."
SOURCE_FACTS = ("ALPHA=9247", "BRAVO=3301", "REFERENCE=203")
FINAL_FACT = "LATEST_BASELINE=888"
ANSWER = "ALPHA=9247, BRAVO=3301, LATEST_BASELINE=888"
OUTPUT_LIMIT_DETAIL = "model stopped at its token limit"
UNFINISHED = "Owned incomplete response must stay out of history."
REDUCED_FAILURES = {
    "reduced-unauthorized": ("failed", "model HTTP 401 (check endpoint, credentials and tool support)"),
    "reduced-rate-limit": ("failed", "model HTTP 429 (rate limited)"),
    "final-failure": ("failed", "model HTTP 503 (check endpoint, credentials and tool support)"),
    "reduced-transfer": ("failed", "model connection or TLS transfer failed"),
    "reduced-timeout": ("timeout", "model request timed out"),
    "reduced-empty": ("failed", "model returned a complete empty response"),
}
REASONING_CASES = {
    "recover-thinking": (dict(enable_thinking=True, omlx_chat_template="owned-template"),
                         dict(enable_thinking=False, chat_template_kwargs={"chat_template": "owned-template"})),
    "recover-effort": (dict(reasoning_effort="high", reasoning_capabilities=["high", "none"]),
                       dict(reasoning_effort="none")),
    "recover-mandatory-effort": (dict(reasoning_effort="high", reasoning_capabilities=["high"]),
                                 dict(reasoning_effort="high")),
    "recover-provider-default": ({}, {}),
}
CHECKPOINT = "DUNLIN_CONTEXT_CHECKPOINT_V1:"
ERROR_DETAIL = "OWNED_PROVIDER_BODY_MUST_NOT_ENTER_CLIENT"
SECRET = b"owned-fixture-context-key"
FILES = {
    f"data-{index}.txt": f"{fact}\n" + ((f"owned fixture padding {index} " * 205) + "\n") * 2
    for index, fact in enumerate((*SOURCE_FACTS, FINAL_FACT), 1)
}


def assert_paired(messages):
    pending = []
    for row in messages:
        if row["role"] == "tool":
            assert pending and row["tool_call_id"] == pending.pop(0), row
        else:
            assert not pending and row["role"] in ("user", "system", "assistant"), row
            pending = [tool["id"] for tool in (row.get("tool_calls") or [])]
    assert not pending, pending


def tool_results(messages):
    return [(row["tool_call_id"], row["content"]) for row in messages if row["role"] == "tool"]


def check_receipt(path, text, raw):
    data = text.encode()
    line_count = text.count("\n") + int(bool(text) and not text.endswith("\n"))
    assert json.loads(raw) == dict(path=path, text=text, sha256=hashlib.sha256(data).hexdigest(),
                                  offset=0, nextOffset=len(data), totalBytes=len(data), truncated=False,
                                  lineCount=line_count)


def read_tool(mode, index):
    # Numbered reads exercise semantic summarization. Byte pages have a
    # deterministic projection that can settle recovery before a summary.
    if mode == "recover-file-pages" or index == len(FILES):
        return "read_file", "path"
    return "read", "file_path"


def check_source_receipt(mode, index, path, text, raw):
    if read_tool(mode, index)[0] == "read_file":
        check_receipt(path, text, raw)
        return
    lines = [dict(number=number, text=line) for number, line in enumerate(text.splitlines(), 1)]
    expected = dict(path=path, offset=1, lines=lines, totalLines=len(lines),
                    truncated=False, nextOffset=None)
    if sys.platform == "darwin":
        expected["eof"] = True
        assert json.loads(raw)["eof"] is True
    assert json.loads(raw) == expected


def check_prefix(messages, count, observed, mode):
    receipts = tool_results(messages)
    assert len(receipts) == count
    assert receipts[:len(observed)] == observed
    for index, ((call, raw), (path, text)) in enumerate(zip(receipts, FILES.items()), 1):
        assert call == f"owned-read-{index}"
        check_source_receipt(mode, index, path, text, raw)
    observed[:] = receipts


def usage_for(index):
    return dict(prompt_tokens=100 + index, completion_tokens=10 + index, total_tokens=110 + 2 * index)


def output(message, index, finish="stop"):
    return dict(choices=[dict(index=0, message=dict(role="assistant", **message), finish_reason=finish)],
                usage=usage_for(index))


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def response(self, request, size):
        peer = self.server
        index = len(peer.requests)
        messages = request["messages"]
        assert request["model"] == "owned-context" and not request["stream"], request.keys()
        last = messages[-1].get("content")
        summary = isinstance(last, str) and last.startswith(CHECKPOINT)
        if peer.mode in REASONING_CASES:
            options, auxiliary = REASONING_CASES[peer.mode]
            expected = {key: options[key] for key in ("enable_thinking", "reasoning_effort") if key in options}
            if "omlx_chat_template" in options:
                expected["chat_template_kwargs"] = {"chat_template": options["omlx_chat_template"]}
            if summary:
                expected = auxiliary
            observed = {key: request[key] for key in ("enable_thinking", "reasoning_effort", "chat_template_kwargs")
                        if key in request}
            assert observed == expected, (peer.mode, summary, observed, expected)
        else:
            assert request["enable_thinking"] is False, request.keys()
        assert_paired(messages)
        if peer.mode == "ordinary-retry":
            assert not request.get("tools") and not tool_results(messages)
            assert index in (1, 2)
            if index == 1:
                peer.control_messages = messages
                return 503, "ordinary-failure", dict(error=dict(message=ERROR_DETAIL))
            assert messages == peer.control_messages
            return 200, "ordinary-retry", output(dict(content=ANSWER), index)
        code = "invalid_request_error" if peer.mode == "unknown" else "context_length_exceeded"
        overflow = dict(error=dict(code=code, type="invalid_request_error", message=ERROR_DETAIL))
        if index <= len(FILES):
            assert request.get("tools"), "main request lost tool catalog"
            assert sum(row["role"] == "user" and row["content"] == PROMPT for row in messages) == 1
            check_prefix(messages, index - 1, peer.full_receipts, peer.mode)
            name, argument = read_tool(peer.mode, index)
            call = dict(id=f"owned-read-{index}", type="function",
                        function=dict(name=name, arguments=json.dumps({argument: list(FILES)[index - 1]})))
            return 200, "read", output(dict(content=None, tool_calls=[call]), index, "tool_calls")
        if index == len(FILES) + 1:
            check_prefix(messages, len(FILES), peer.full_receipts, peer.mode)
            peer.original_system = [row for row in messages if row["role"] == "system"]
            assert any(SYSTEM in row["content"] for row in peer.original_system)
            peer.overflow_size = size
            return (403 if peer.mode == "recover-403" else 400), "overflow", overflow
        if summary:
            assert peer.mode not in ("unknown", "disabled", "disabled-unknown"), "unexpected context recovery"
            assert not request.get("tools") and not request.get("tool_choice"), request.keys()
            quote = "Original task for reference only. Do not answer it.\n"
            assert messages[0]["role"] == "user" and messages[0]["content"].startswith(quote), messages[0]
            assert json.loads(messages[0]["content"][len(quote):]) == PROMPT
            assert all(row.get("content") != PROMPT for row in messages)
            assert 0 < request["max_tokens"] < 4096 and size < peer.overflow_size
            assert all(receipt in peer.full_receipts[:-1] for receipt in tool_results(messages))
            source = json.dumps(messages, ensure_ascii=False)
            facts = [fact for fact in SOURCE_FACTS if fact in source]
            assert facts, "summary had none of the settled fixture facts"
            assert ERROR_DETAIL not in source
            peer.summarized_facts.update(facts)
            if peer.mode == "summary-failure":
                return 503, "summary-failure", dict(error=dict(message=ERROR_DETAIL))
            if peer.mode == "deadline":
                peer.release.wait(4)
            return 200, "summary", output(dict(content="Observed facts: " + ", ".join(facts)), index)

        if peer.mode == "reduced-output-limit" and peer.requests[-2].get("phase") == peer.mode:
            assert not request.get("tools") and not request.get("tool_choice")
            assert messages[:-2] == peer.reduced_output_messages
            assert messages[-2] == dict(role="assistant", content=UNFINISHED)
            assert messages[-1]["role"] == "user"
            assert messages[-1]["content"].startswith("Continue the preceding assistant answer")
            # Echoing the prefix provides no new text. The bounded continuation
            # must stop without publishing the draft or running the tools again.
            return 200, "output-continuation", output(dict(content=UNFINISHED), index, "length")

        assert request.get("tools"), "main continuation lost tool catalog"
        assert sum(row["role"] == "user" and row["content"] == PROMPT for row in messages) == 1
        assert [row for row in messages if row["role"] == "system"] == peer.original_system
        if peer.mode in REDUCED_FAILURES and size >= peer.overflow_size:
            assert tool_results(messages) == peer.full_receipts
            return 200, "canonical-replay", output(dict(content=ANSWER), index)
        assert size < peer.overflow_size, (size, peer.overflow_size)
        if peer.mode == "recover-file-pages":
            first, *rest = peer.full_receipts
            receipts = tool_results(messages)
            call, projected = receipts[0]
            page = json.loads(first[1])
            del page["text"]
            assert call == first[0] and json.loads(projected) == dict(page, pageTextCompacted=True)
            assert receipts[1:] == rest
            return 200, "final", output(dict(content=ANSWER), index)
        assert tool_results(messages) == peer.full_receipts[-1:]
        projected = json.dumps(messages, ensure_ascii=False)
        assert ERROR_DETAIL not in projected
        assert all(fact in projected for fact in SOURCE_FACTS)
        projected_text = "\n".join(row["content"] for row in messages if isinstance(row.get("content"), str))
        assert all(raw not in projected_text for _, raw in peer.full_receipts[:-1])
        if peer.mode == "second-overflow":
            return 400, "second-overflow", overflow
        if peer.mode == "final-failure":
            return 503, "final-failure", dict(error=dict(message=ERROR_DETAIL))
        if peer.mode == "reduced-unauthorized":
            return 401, peer.mode, dict(error=dict(message=ERROR_DETAIL))
        if peer.mode == "reduced-rate-limit":
            return 429, peer.mode, dict(error=dict(message=ERROR_DETAIL))
        if peer.mode in ("reduced-transfer", "reduced-timeout"):
            return None, peer.mode, {}
        if peer.mode == "reduced-empty":
            return 200, peer.mode, output(dict(content=""), index)
        if peer.mode == "reduced-output-limit":
            peer.reduced_output_messages = messages
            return 200, peer.mode, output(dict(content=UNFINISHED), index, "length")
        return 200, "final", output(dict(content=ANSWER), index)

    def do_POST(self):
        peer = self.server
        try:
            assert self.path == "/v1/chat/completions" and self.headers["Authorization"] == (
                "Bearer " + SECRET.decode())
            body = self.rfile.read(int(self.headers["Content-Length"]))
            request = {}
            peer.requests.append(request)
            status, phase, payload = self.response(json.loads(body), len(body))
            request.update(status=status, phase=phase, bytes=len(body), usage=payload.get("usage"))
        except Exception:
            peer.errors.append(traceback.format_exc())
            status, payload = 500, dict(error=dict(message="owned fixture contract failed"))
        if status is None:
            if phase == "reduced-timeout":
                peer.release.wait(4)
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError as error:
                if phase != "reduced-timeout" or error.errno != errno.ENOTCONN:
                    raise
            return
        response = wire(payload)
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        try:
            self.wfile.write(response)
        except (BrokenPipeError, ConnectionResetError):
            assert peer.mode == "deadline"
        finally:
            if peer.mode == "deadline" and len(peer.requests) > len(FILES) + 1:
                peer.summary_finished.set()


def receipt_reader(state):
    # A writable observer can remove the WAL and SHM on close, breaking the
    # desktop's next read-only trajectory query before it sees any receipts.
    uri = (state / "conversations.sqlite").absolute().as_uri() + "?mode=ro"
    return closing(sqlite3.connect(uri, uri=True))


def receipt_state(state, observed, mode):
    with receipt_reader(state) as db:
        state_json, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        runs = db.execute("SELECT id,status FROM run_records WHERE chat='owned'").fetchall()
        rows = db.execute("""SELECT run,call_id,name,arguments,stage,outcome,result
                             FROM tool_records WHERE chat='owned' ORDER BY id""").fetchall()
        grants, = db.execute("SELECT count(*) FROM grant_records WHERE chat='owned'").fetchone()
    assert grants == 0
    assert len(runs) == 1, runs
    messages = json.loads(state_json)["messages"]
    assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
    assert_paired(messages)
    assert tool_results(messages) == observed and len(observed) == len(FILES)
    assert len(rows) == len(FILES), rows
    for index, ((run, call, name, args, stage, outcome, result), (path, expected)) in enumerate(
        zip(rows, FILES.items()), 1
    ):
        tool, argument = read_tool(mode, index)
        assert (run, call, name, stage, outcome) == (
            runs[0][0], f"owned-read-{index}", tool, "committed", "completed")
        assert json.loads(args)[argument] == path and result == observed[index-1][1]
        check_source_receipt(mode, index, path, expected, result)
    return state_json, runs, rows


def verify_trace(sdk, state, requests, status, *, no_retry=False):
    def read(op, **args):
        reply = sdk.take(sdk.lib.dc_read_trajectory(os.fsencode(state), wire(dict(op=op, chat="owned", **args))))
        assert reply["ok"], reply
        return reply["data"]

    segment, = read("trace.segments")["items"]
    exported = read("trace.export", segment=segment["id"])
    assert not exported["more"], exported["nextCursor"]
    events = sorted(exported["items"], key=lambda row: row["id"])
    if no_retry:
        assert not any(row["kind"].startswith("model.retry.") for row in events), events
    starts = [row for row in events if row["kind"] in ("model.request", "context.model.request")]
    ends = [row for row in events if row["kind"] in ("model.request.end", "context.model.end")]
    reports = [row for row in events if row["kind"] in ("model.metrics", "context.model.metrics")]
    expected = [row["usage"] for row in requests if row["usage"] is not None]
    assert segment["status"] == status, segment
    assert len(starts) == len(ends) == len(reports) == len(requests), (len(events), len(requests))
    assert len({row["attempt"] for row in starts}) == len(requests), starts
    assert [row["attempt"] for row in starts] == [row["attempt"] for row in ends]
    observed = [row["body"]["total_tokens"] for row in reports if row["body"]["usage_present"]]
    assert observed == [row["total_tokens"] for row in expected], observed
    assert segment["usage"] == dict(
        inputTokens=sum(row["prompt_tokens"] for row in expected),
        outputTokens=sum(row["completion_tokens"] for row in expected),
        totalTokens=sum(row["total_tokens"] for row in expected),
        partial=True,
    ), segment["usage"]
    assert ERROR_DETAIL not in json.dumps(exported) and SECRET.decode() not in json.dumps(exported)
    return events


def fixture(sdk, root, mode):
    root.mkdir(mode=0o700)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in FILES.items():
        item = work / path
        item.write_text(text)
        item.chmod(0o444)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.mode, peer.requests, peer.errors, peer.summarized_facts = mode, [], [], set()
        peer.full_receipts = []
        peer.release, peer.summary_finished = threading.Event(), threading.Event()
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned overflow", os.fsencode(work))
                cfg = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                           protocol="chat", stream=False, desktop_tools="readOnly", max_tokens=128,
                           system_prompt=SYSTEM, enable_thinking=False,
                           task_timeout_ms=1750 if mode == "deadline" else 12_000)
                if mode in REASONING_CASES:
                    cfg.pop("enable_thinking")
                    cfg.update(REASONING_CASES[mode][0])
                if mode in ("recover-known", "disabled"):
                    cfg["desktop_context"] = dict(
                        modelLimit=131072, deploymentLimit=0, selectedLimit=131072, outputLimit=4096,
                        requestedOutput=128, reserve=128, strategy="semantic", automatic=mode == "recover-known",
                        threshold=.8, retainTurns=2, summaryOutput=128)
                if mode == "disabled-unknown":
                    cfg["desktop_context_recovery"] = False
                if mode == "reduced-output-limit":
                    cfg["desktop_retry_policy"] = "normal"
                if mode in REDUCED_FAILURES:
                    cfg["desktop_retry_policy"] = dict(mode="always", backoff=dict(
                        initialDelayMs=100, maxDelayMs=100, jitterRatio=0))
                if mode == "reduced-timeout":
                    cfg["timeout_ms"] = 1200
                result = sdk.take(sdk.lib.dc_run_with_secret(store, b"owned", wire(cfg), PROMPT.encode(), None, SECRET))
            finally:
                sdk.lib.dc_close(store)
            peer.release.set()
            if mode == "deadline":
                assert peer.summary_finished.wait(2), peer.requests
            assert not peer.errors, peer.errors
            evidence = receipt_state(state, peer.full_receipts, mode)
            request_count = len(peer.requests)
            cold_store = sdk.lib.dc_open(os.fsencode(state))
            assert cold_store
            sdk.lib.dc_close(cold_store)
            assert receipt_state(state, peer.full_receipts, mode) == evidence and len(peer.requests) == request_count
            assert {item.name: item.read_text() for item in work.iterdir()} == FILES
            assert ERROR_DETAIL not in json.dumps(result) and ERROR_DETAIL not in evidence[0]
            assert peer.requests and all(peer.requests), peer.requests
            phases = [entry["phase"] for entry in peer.requests]
            assert phases[:5] == ["read"] * 4 + ["overflow"], phases
            print(json.dumps(dict(case=mode, status=result["status"], phases=phases,
                                  bytes=[row["bytes"] for row in peer.requests], receipts=len(evidence[2])),
                             sort_keys=True), flush=True)
            if mode == "recover-file-pages":
                assert result["status"] == "completed" and result["text"] == ANSWER, result
                assert phases[5:] == ["final"], phases
            elif mode in ("recover", "recover-known", "recover-403", *REASONING_CASES):
                assert result["status"] == "completed" and result["text"] == ANSWER, result
                assert phases[-1] == "final" and all(phase == "summary" for phase in phases[5:-1]), phases
                assert phases.count("summary") >= 2, phases
                assert peer.summarized_facts == set(SOURCE_FACTS)
            elif mode == "unknown":
                assert result["status"] == "failed" and "model HTTP 400" in result["text"], result
                assert len(phases) == 5, phases
            elif mode in ("disabled", "disabled-unknown"):
                assert result["status"] == "budget" and len(phases) == 5, (result, phases)
            elif mode == "summary-failure":
                assert result["status"] in ("budget", "failed"), result
                assert phases[5:] == ["summary-failure"], phases
            elif mode == "second-overflow":
                assert result["status"] == "budget" and phases[-1] == mode, (result, phases)
                assert all(phase == "summary" for phase in phases[5:-1]), phases
            elif mode in REDUCED_FAILURES:
                assert phases[-1] == mode and phases.count(mode) == 1, (result, phases)
                assert phases[5:-1] and all(phase == "summary" for phase in phases[5:-1]), phases
                expected_status, detail = REDUCED_FAILURES[mode]
                assert result["status"] == expected_status and result["text"] == detail, result
                verify_trace(sdk, state, peer.requests, expected_status, no_retry=True)
            elif mode == "reduced-output-limit":
                assert phases[-2:] == [mode, "output-continuation"] and phases.count(mode) == 1, phases
                assert phases[5:-2] and all(phase == "summary" for phase in phases[5:-2]), phases
                assert UNFINISHED not in evidence[0]
                verify_trace(sdk, state, peer.requests, "budget")
                response = sdk.take(sdk.lib.dc_read_view(
                    os.fsencode(state), wire(dict(op="chat.outcomes", chat="owned"))))
                assert response["ok"], response
                outcome, = response["data"]
                assert result["status"] == "budget" and result["text"] == OUTPUT_LIMIT_DETAIL, result
                assert result.get("budgetKind") == "model_output", result
                assert outcome["detail"] == OUTPUT_LIMIT_DETAIL and outcome["budgetKind"] == "model_output", outcome
                assert outcome["canContinue"] and outcome["hasToolResults"], outcome
            elif mode == "deadline":
                assert result["status"] == "timeout" and phases[5:] == ["summary"], (result, phases)
            if mode not in (*REDUCED_FAILURES, "deadline", "reduced-output-limit"):
                verify_trace(sdk, state, peer.requests, result["status"])
        finally:
            peer.release.set()
            peer.shutdown()
            worker.join()


def ordinary_retry_control(sdk, root):
    root.mkdir(mode=0o700)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.mode, peer.requests, peer.errors = "ordinary-retry", [], []
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned ordinary retry", os.fsencode(work))
                config = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                              protocol="chat", stream=False, desktop_tools="noTools", max_tokens=128,
                              enable_thinking=False, task_timeout_ms=12_000, desktop_retry_policy="normal")
                result = sdk.take(sdk.lib.dc_run_with_secret(
                    store, b"owned", wire(config), b"Use one ordinary response.", None, SECRET))
            finally:
                sdk.lib.dc_close(store)
            assert result["status"] == "completed" and result["text"] == ANSWER, result
            assert not peer.errors, peer.errors
            assert [row["phase"] for row in peer.requests] == ["ordinary-failure", "ordinary-retry"]
            events = verify_trace(sdk, state, peer.requests, "completed")
            assert len([row for row in events if row["kind"] == "model.retry.scheduled"]) == 1
            assert not list(work.iterdir())
            print("PASS ordinary HTTP 503 retry without context recovery", flush=True)
        finally:
            peer.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    modes = ("recover", "recover-file-pages", "recover-known", "recover-403", *REASONING_CASES, "unknown", "disabled", "disabled-unknown",
             "summary-failure", "second-overflow", "deadline", "reduced-output-limit", *REDUCED_FAILURES,
             "ordinary-retry")
    parser.add_argument("--case", choices=modes, action="append")
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    for name, sig in (
        ("dc_run_with_secret", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p, C.c_char_p]),
        ("dc_read_trajectory", [C.c_char_p, C.c_char_p]),
        ("dc_read_view", [C.c_char_p, C.c_char_p]),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = sig, C.c_void_p
    with tempfile.TemporaryDirectory(prefix="provider-context-recovery-", dir=args.scratch) as folder:
        for mode in args.case or modes:
            if mode == "ordinary-retry":
                ordinary_retry_control(sdk, Path(folder) / mode)
            else:
                fixture(sdk, Path(folder) / mode, mode)
    print("PASS settled receipt integrity, same-run recovery, bounded summary, trace usage and terminal controls")


if __name__ == "__main__":
    main()
