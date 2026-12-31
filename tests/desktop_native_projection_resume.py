#!/usr/bin/env python3
"""恢复回归：原生续接回合中的临时请求视图/合法投影推进后，重试不应误报状态无效。"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sys
import tempfile

from protocol_e2e import OPAQUE, response_payload
from desktop_fixture_sqlite import connect
from desktop_native_resume_state import Desktop, VIEW, VIEW_DIGEST, PROOF

PROMPT = "Read the owned file."
REPLY = "Completed after owned projection resume."


def sse_message(blocks, stop_reason, ident):
    usage = {"input_tokens": 20, "output_tokens": 20, "cache_read_input_tokens": 0, "cache_creation_input_tokens": 0}
    final = {"id": ident, "type": "message", "role": "assistant", "content": blocks,
             "stop_reason": stop_reason, "usage": usage}
    events = [{"type": "message_start", "message": dict(final, content=[], stop_reason=None)},
              {"type": "ping"}]
    for index, block in enumerate(blocks):
        if block["type"] == "thinking":
            initial = {"type": "thinking", "thinking": "", "signature": ""}
            deltas = [{"type": "thinking_delta", "thinking": block["thinking"]},
                      {"type": "signature_delta", "signature": block["signature"]}]
        elif block["type"] == "tool_use":
            initial = dict(block, input={})
            encoded = json.dumps(block["input"], ensure_ascii=False, separators=(",", ":"))
            deltas = [{"type": "input_json_delta", "partial_json": encoded[:len(encoded) // 2]},
                      {"type": "input_json_delta", "partial_json": encoded[len(encoded) // 2:]}]
        else:
            initial = {"type": "text", "text": ""}
            text = block["text"]
            deltas = [{"type": "text_delta", "text": text[:8]}, {"type": "text_delta", "text": text[8:]}]
        events.append({"type": "content_block_start", "index": index, "content_block": initial})
        events.extend({"type": "content_block_delta", "index": index, "delta": delta} for delta in deltas)
        events.append({"type": "content_block_stop", "index": index})
    events.extend([{"type": "message_delta", "delta": {"stop_reason": stop_reason},
                    "usage": {"output_tokens": 20}}, {"type": "message_stop"}])
    return b"".join(b"event: " + e["type"].encode() + b"\ndata: " +
                    json.dumps(e, ensure_ascii=False, separators=(",", ":")).encode() + b"\n\n" for e in events)


def malformed_tool_stream(ident):
    usage = {"input_tokens": 20, "output_tokens": 20}
    final = {"id": ident, "type": "message", "role": "assistant", "content": [],
             "stop_reason": "tool_use", "usage": usage}
    events = [
        {"type": "message_start", "message": dict(final, content=[], stop_reason=None)},
        {"type": "content_block_start", "index": 0,
         "content_block": {"type": "tool_use", "id": "bad-quoted", "name": "read_file", "input": {}}},
        {"type": "content_block_delta", "index": 0,
         "delta": {"type": "input_json_delta", "partial_json": "{\"path\":"}},
        {"type": "content_block_stop", "index": 0},
        {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 20}},
        {"type": "message_stop"},
    ]
    return b"".join(b"event: " + e["type"].encode() + b"\ndata: " +
                    json.dumps(e, ensure_ascii=False, separators=(",", ":")).encode() + b"\n\n" for e in events)


class Model:
    def __init__(self):
        self.requests = []

    def response(self, index):
        if index == 1:
            blocks = [{"type": "thinking", "thinking": "Owned read.", "signature": OPAQUE},
                      {"type": "tool_use", "id": "read-1", "name": "read_file",
                       "input": {"path": "observed.txt"}}]
            return 200, "text/event-stream", sse_message(blocks, "tool_use", "owned-1")
        if index == 2:
            return 200, "text/event-stream", malformed_tool_stream("owned-bad")
        if index == 3:
            blocks = [{"type": "thinking", "thinking": "Owned repair.", "signature": OPAQUE},
                      {"type": "tool_use", "id": "read-2", "name": "read_file",
                       "input": {"path": "observed.txt"}}]
            return 200, "text/event-stream", sse_message(blocks, "tool_use", "owned-3")
        if index == 4:
            return 503, "application/json", b'{"error":{"message":"Owned retry interruption"}}'
        blocks = [{"type": "text", "text": REPLY}]
        return 200, "text/event-stream", sse_message(blocks, "end_turn", "owned-final")


def run_case(library, legacy, drift=False):
    with tempfile.TemporaryDirectory(prefix="dunlin-projection-resume-") as root:
        root = Path(root)
        state, work = root / "state", root / "work"
        state.mkdir(parents=True, mode=0o700)
        work.mkdir(mode=0o700)
        (work / "observed.txt").write_text("Owned projection observation.\n", encoding="utf-8")
        import http.server
        import threading
        model = Model()

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                raw = self.rfile.read(int(self.headers["Content-Length"]))
                model.requests.append(json.loads(raw))
                status, content_type, body = model.response(len(model.requests))
                self.send_response(status)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass

        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as peer:
            thread = threading.Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                config = dict(
                    base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                    protocol="anthropic", stream=True, max_tokens=512, desktop_tools="readOnly",
                    desktop_context=dict(modelLimit=16384, deploymentLimit=0, selectedLimit=16384,
                                         outputLimit=512, requestedOutput=256, reserve=128,
                                         strategy="semantic", automatic=True, threshold=0.9,
                                         retainTurns=1, summaryOutput=128),
                )
                initial = dict(config, desktop_topic_title=True, task_timeout_ms=120000,
                               timeout_ms=120000) if drift else config
                cfg = json.dumps(initial).encode()
                with closing(Desktop(library, state)) as desktop:
                    assert desktop.lib.dc_add_chat(desktop.store, b"chat", b"Owned projection turn",
                                                   str(work).encode())
                    failed = desktop.run(cfg, PROMPT.encode())
                    assert failed["status"] == "failed" and failed.get("retryRun"), failed
                    with closing(connect(state / "conversations.sqlite")) as sql:
                        [raw] = sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()
                    saved = json.loads(raw)
                    assert VIEW in saved, saved.keys()
                    had_hostview = saved[VIEW].get("hostView") is True
                    proposals = [row for row in saved["messages"]
                                 if row.get("role") == "assistant" and row.get("tool_calls")]
                    assert len(proposals) == 2, proposals
                    assert all(len(row.get(PROOF, "")) == 64 for row in proposals), proposals
                    assert all(len(row.get(VIEW_DIGEST, "")) == 64 for row in proposals), proposals
                    if legacy:
                        # 模拟升级前留下的检查点：无顶层摘要和 hostView 标记。
                        saved.pop("_dunlin_native_projection_proof")
                        saved[VIEW].pop("hostView", None)
                        with closing(connect(state / "conversations.sqlite")) as sql, sql:
                            sql.execute("UPDATE chats SET state=? WHERE id='chat'",
                                        (json.dumps(saved),))
                    retry_cfg = json.dumps(config).encode() if drift else cfg
                    result = desktop.take(desktop.lib.dc_retry_chat_turn_with_vault(
                        desktop.store, b"chat", retry_cfg, failed["retryRun"].encode(), None, b"", None))
                    assert result["status"] == "completed" and result["text"] == REPLY, result
                    if not legacy:
                        assert had_hostview, saved[VIEW]
                assert len(model.requests) == 5, len(model.requests)
                print(f"PASS native projection resume legacy={legacy} drift={drift}", flush=True)
            finally:
                peer.shutdown()
                thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    args = parser.parse_args()
    library = args.library.resolve(strict=True)
    for legacy, drift in ((False, False), (True, False), (False, True)):
        run_case(library, legacy, drift)


if __name__ == "__main__":
    main()
