#!/usr/bin/env python3
"""macOS Desktop 输出上限落在可见文本加被截断工具调用后的自动续写回归。"""
import argparse
import ctypes as C
import json
import sqlite3
import sys
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

sys.path.insert(0, str(Path(__file__).resolve().parent))
from macos_desktop_auto_continue import Approve, Cancel, Event, Hooks, encode, load_sdk

CHAT = "owned-output-cap-toolcall"
PROMPT = "Inspect the project and write the result."
FINAL = "Owned result complete."


def encode_wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


def anthropic_frames(seq, kind):
    def block(t, **fields):
        return dict(type=t, **fields)
    frames = [block("message_start", message=dict(
        id=f"m-{seq}", type="message", role="assistant", content=[],
        stop_reason=None, usage=dict(input_tokens=20, output_tokens=1)))]
    if kind.startswith("read"):
        call_id = "read-1" if kind == "read1" else "read-2"
        target = "source.txt" if kind == "read1" else "second.txt"
        frames += [
            block("content_block_start", index=0, content_block=dict(
                type="tool_use", id=call_id, name="shell", input={})),
            block("content_block_delta", index=0, delta=dict(
                type="input_json_delta", partial_json=encode_wire({"command": f"cat {target}"}).decode())),
            block("content_block_stop", index=0),
        ]
        reason, tokens = "tool_use", 20
    elif kind == "cap-tool-text":
        frames += [
            block("content_block_start", index=0, content_block=dict(type="text", text="")),
            block("content_block_delta", index=0, delta=dict(type="text_delta", text="Now writing the result.")),
            block("content_block_stop", index=0),
            block("content_block_start", index=1, content_block=dict(
                type="tool_use", id="cap-1", name="shell", input={})),
            block("content_block_delta", index=1, delta=dict(
                type="input_json_delta", partial_json='{"command":"printf truncated')),
            block("content_block_stop", index=1),
        ]
        reason, tokens = "max_tokens", 4096
    elif kind == "cap-tool-empty":
        frames += [
            block("content_block_start", index=0, content_block=dict(
                type="tool_use", id="cap-2", name="shell", input={})),
            block("content_block_delta", index=0, delta=dict(
                type="input_json_delta", partial_json='{"command":"printf truncated')),
            block("content_block_stop", index=0),
        ]
        reason, tokens = "max_tokens", 4096
    elif kind == "cap-text":
        frames += [
            block("content_block_start", index=0, content_block=dict(type="text", text="")),
            block("content_block_delta", index=0, delta=dict(type="text_delta", text="Owned partial answer.")),
            block("content_block_stop", index=0),
        ]
        reason, tokens = "max_tokens", 4096
    elif kind == "cap-empty":
        frames += [
            block("content_block_start", index=0, content_block=dict(
                type="thinking", thinking="")),
            block("content_block_delta", index=0, delta=dict(type="thinking_delta", thinking="fixture")),
            block("content_block_delta", index=0, delta=dict(type="signature_delta", signature="owned")),
            block("content_block_stop", index=0),
        ]
        reason, tokens = "max_tokens", 4096
    else:
        frames += [
            block("content_block_start", index=0, content_block=dict(type="text", text="")),
            block("content_block_delta", index=0, delta=dict(type="text_delta", text=FINAL)),
            block("content_block_stop", index=0),
        ]
        reason, tokens = "end_turn", 8
    frames += [block("message_delta", delta=dict(stop_reason=reason), usage=dict(output_tokens=tokens)),
               block("message_stop")]
    return frames


def chat_frames(seq, kind):
    """构造 Chat 流式分片；截断工具调用只提供不完整参数，不能被当成有效提案。"""
    frames = []
    if kind.startswith("read"):
        call_id = "read-1" if kind == "read1" else "read-2"
        target = "source.txt" if kind == "read1" else "second.txt"
        delta = dict(role="assistant", content=None, tool_calls=[dict(
            index=0, id=call_id, type="function", function=dict(
                name="shell", arguments=encode_wire({"command": f"cat {target}"}).decode()))])
        reason = "tool_calls"
    elif kind == "cap-tool-text":
        frames.append(dict(choices=[dict(index=0, delta=dict(role="assistant", content="Now writing the result."),
                                         finish_reason=None)]))
        delta = dict(tool_calls=[dict(
            index=0, id="cap-1", type="function", function=dict(
                name="shell", arguments='{"command":"printf truncated'))])
        reason = "length"
    elif kind == "cap-tool-empty":
        delta = dict(role="assistant", content=None, tool_calls=[dict(
            index=0, id="cap-2", type="function", function=dict(
                name="shell", arguments='{"command":"printf truncated'))])
        reason = "length"
    elif kind == "cap-text":
        frames.append(dict(choices=[dict(index=0, delta=dict(role="assistant", content="Owned partial answer."),
                                         finish_reason=None)]))
        delta = {}
        reason = "length"
    elif kind == "cap-empty":
        delta = dict(role="assistant", content=None, reasoning_content="fixture reasoning")
        reason = "length"
    else:
        frames.append(dict(choices=[dict(index=0, delta=dict(role="assistant", content=FINAL),
                                         finish_reason=None)]))
        delta = {}
        reason = "stop"
    frames.append(dict(choices=[dict(index=0, delta=delta, finish_reason=None)]))
    frames.append(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
    frames.append(dict(choices=[], usage=dict(prompt_tokens=20, completion_tokens=4096 if reason == "length" else 20)))
    return frames


def sse_bytes(protocol, seq, kind):
    frames = anthropic_frames(seq, kind) if protocol == "anthropic" else chat_frames(seq, kind)
    if protocol == "anthropic":
        return b"".join(b"event: " + f["type"].encode() + b"\ndata: " + encode(f) + b"\n\n"
                        for f in frames)
    return b"".join(b"data: " + encode(f) + b"\n\n" for f in frames) + b"data: [DONE]\n\n"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        expected = "/v1/messages" if self.server.protocol == "anthropic" else "/v1/chat/completions"
        assert self.path == expected, self.path
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        seq = len(self.server.requests)
        kind = self.server.order[seq - 1] if seq <= len(self.server.order) else "done"
        body = sse_bytes(self.server.protocol, seq, kind)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run_case(sdk, stage, protocol, case, order, expected):
    with TemporaryDirectory(prefix=f"output-cap-toolcall-{protocol}-{case}-", dir=stage) as directory:
        root = Path(directory)
        state, project = root / "state", root / "project"
        state.mkdir(mode=0o700)
        project.mkdir(mode=0o700)
        (project / "source.txt").write_text("owned source\n", encoding="utf-8")
        (project / "second.txt").write_text("owned second\n", encoding="utf-8")

        def take(pointer):
            assert pointer
            try:
                return json.loads(C.string_at(pointer))
            finally:
                sdk.dc_free(pointer)

        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
            server.protocol, server.order, server.requests = protocol, list(order), []
            peer = Thread(target=server.serve_forever, daemon=True)
            peer.start()
            events, approvals = [], []

            @Approve
            def approve(_, name, arguments):
                approvals.append((name.decode(), json.loads(arguments)))
                return 1

            @Event
            def event(_, name, detail):
                if name in (b"turn.auto_continue", b"model.request.end", b"tool.pre_execute", b"delta"):
                    events.append((name.decode(), detail.decode(), len(server.requests)))

            owner = worker = None
            try:
                owner = sdk.dc_open(bytes(state))
                assert owner
                created = take(sdk.dc_workspace_request(owner, encode(dict(
                    op="projects.create", id="owned", name="Owned", path=str(project),
                    instructions="", model="", policy="ask", context=[]))))
                assert created["ok"], created
                assert sdk.dc_add_chat(owner, CHAT.encode(), b"Owned", bytes(project))
                permission = take(sdk.dc_workspace_request(owner, encode(
                    dict(op="permissions.set", chat=CHAT, mode="request"))))
                assert permission["ok"], permission
                worker = sdk.dc_open_chat_worker(owner, CHAT.encode())
                assert worker
                settings = dict(
                    base_url=f"http://127.0.0.1:{server.server_port}/v1", protocol=protocol,
                    model="fixture", stream=True, desktop_tools="ask", max_tokens=4096,
                    task_timeout_ms=10000, tool_timeout_ms=1000, desktop_context=dict(
                        modelLimit=131072, deploymentLimit=0, selectedLimit=65536,
                        outputLimit=4096, requestedOutput=4096, reserve=256, strategy="recent",
                        automatic=True, threshold=0.8, retainTurns=2, summaryOutput=1024))
                committed = C.c_int()
                result = take(sdk.dc_run_message_with_live_permissions(
                    worker, CHAT.encode(), encode(settings), PROMPT.encode(),
                    C.byref(Hooks(None, event, approve, Cancel(lambda _: 0))),
                    b"owned-token", None, C.byref(committed), None, None, None, None))
            finally:
                if worker:
                    sdk.dc_close(worker)
                if owner:
                    sdk.dc_close(owner)
                server.shutdown()
                peer.join()
        with closing(sqlite3.connect((state / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
            checkpoint = json.loads(db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()[0])
            records = db.execute("SELECT call_id,stage FROM tool_records WHERE chat=? ORDER BY id",
                                 (CHAT,)).fetchall()
        requests = server.requests
        starts = [detail for name, detail, _ in events if name == "turn.auto_continue"]
        executed = [detail for name, detail, _ in events if name == "tool.pre_execute"]
        deltas = [detail for name, detail, _ in events if name == "delta"]
        assert committed.value == 1
        assert result["status"] == expected["status"], (result, len(requests), events)
        assert len(requests) == expected["requests"], (len(requests), events)
        assert not approvals and not [p for p in project.iterdir() if p.name not in ("source.txt", "second.txt")]
        assert [m["content"] for m in checkpoint["messages"] if m["role"] == "user" and isinstance(m.get("content"), str)] == [PROMPT]
        assert not any("cap-1" in json.dumps(row) or "cap-2" in json.dumps(row)
                       for row in checkpoint["messages"]), checkpoint["messages"]
        assert not any("truncated" in json.dumps(row) for row in checkpoint["messages"]), checkpoint["messages"]
        if expected["auto_continue"]:
            assert result["status"] == "completed" and result["text"] == FINAL, result
            assert len(starts) == 1 and "model_output" in starts[0], starts
            assert executed == ["read-1", "read-2"], executed
            assert records == [("read-1", "committed"), ("read-2", "committed")], records
            assert FINAL in deltas, deltas
            if protocol == "anthropic":
                # Anthropic 的 system 是文本块数组，按序列化内容核对注入的续写指引。
                assert "The preceding proposal reached the model output limit" in json.dumps(requests[2].get("system"))
                assert requests[0]["system"] == requests[1]["system"]
        else:
            # 正文草稿上限仍先走不携带工具的正文续写，耗尽后不由分段恢复重试工具。
            assert result["status"] == "budget" and result.get("budgetKind") == "model_output", result
            assert not requests[2].get("tools"), list(requests[2])
            assert records == [("read-1", "committed")], records
            assert executed == ["read-1"], executed
        print(f"PASS {protocol} {case}: status={result['status']} requests={len(requests)} "
              f"records={records} continue={starts}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("scratch", type=Path)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the fixture requires macOS")
    library = args.library.resolve(strict=True)
    stage = args.scratch.resolve(strict=False)
    stage.mkdir(parents=True, exist_ok=True)
    sdk = load_sdk(library)
    for protocol in ("anthropic", "chat"):
        for case, order in (
            ("cap-tool-text", ["read1", "cap-tool-text", "read2", "done"]),
            ("cap-tool-empty", ["read1", "cap-tool-empty", "read2", "done"]),
        ):
            run_case(sdk, stage, protocol, case, order,
                     dict(status="completed", requests=4, auto_continue=True))
        run_case(sdk, stage, protocol, "cap-text", ["read1", "cap-text", "cap-empty"],
                 dict(status="budget", requests=3, auto_continue=False))


if __name__ == "__main__":
    main()
