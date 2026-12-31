#!/usr/bin/env python3
"""DSH compaction-basic 设计契约：T=min(W*0.8,W-O-headroom)、R=(W-O)*0.16、结构化 checkpoint。"""
import ctypes as C
import http.server
import json
import os
import pathlib
import socketserver
import sys
import tempfile
import threading

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_messages", [P, S], P),
    ("dc_run", [P, S, S, S, P], P),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        last = request["messages"][-1]
        content = last.get("content") if isinstance(last.get("content"), str) else ""
        if content.startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
            self.server.summaries.append(request)
            answer = ("## Primary Request and Intent\n- DSH_CHECKPOINT_OK preserve exact turns\n\n"
                      "## Key Technical Concepts\n- compaction-basic\n\n"
                      "## Files and Code\n- (none)\n\n"
                      "## Errors and Fixes\n- (none)\n\n"
                      "## Pending Jobs\n- (none)\n\n"
                      "## Current Work\n- continue\n\n"
                      "## Next Step\n- answer\n\n"
                      "## Critical Context\n- canonical history remains intact")
        else:
            self.server.primaries.append(request)
            answer = "R" * self.server.answer_size
        body = json.dumps({"choices": [{"index": 0, "message": {"role": "assistant", "content": answer},
                                        "finish_reason": "stop"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Threaded(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def value(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


with tempfile.TemporaryDirectory(prefix="dsh-basic-") as temporary, Threaded(("127.0.0.1", 0), Model) as server:
    server.summaries, server.primaries = [], []
    server.answer_size = 12000
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = pathlib.Path(temporary)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir()
    store = lib.dc_open(os.fsencode(state))
    assert store and lib.dc_add_chat(store, b"chat", b"DSH basic", os.fsencode(work))
    config = {"base_url": f"http://127.0.0.1:{server.server_port}/v1", "model": "fixture",
              "protocol": "chat", "stream": False, "desktop_tools": "noTools", "max_tokens": 4096,
              "desktop_context": {"modelLimit": 100000, "deploymentLimit": 0, "selectedLimit": 100000,
                                  "outputLimit": 4096, "requestedOutput": 4096, "reserve": 512,
                                  "strategy": "semantic", "automatic": True, "threshold": 0.8,
                                  "retainTurns": 2, "summaryOutput": 1024,
                                  "headroomTokens": 65536, "retainRatio": 0.16}}
    raw = json.dumps(config).encode()
    summary_at = None
    for turn in range(1, 10):
        result = value(lib.dc_run(store, b"chat", raw, ("U%02d" % turn + "u" * 11999).encode(), None))
        assert result["status"] == "completed", (turn, result)
        if server.summaries:
            summary_at = turn
            break
    assert summary_at == 6, summary_at
    summary = server.summaries[0]
    prompt = summary["messages"][-1]["content"]
    assert not summary.get("tools") and prompt.startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:")
    assert "## Primary Request and Intent" in prompt and "## Critical Context" in prompt, prompt[:600]
    view = server.primaries[-1]
    texts = [m.get("content") for m in view["messages"] if isinstance(m.get("content"), str)]
    checkpoint = [text for text in texts if text.startswith("Earlier conversation checkpoint")]
    assert len(checkpoint) == 1 and "DSH_CHECKPOINT_OK" in checkpoint[0], texts[-2:]
    assert any(text.startswith("U") and text.endswith("u" * 100) for text in texts)
    # 新请求仍带当前 user 消息；保留的旧原文按 R≈15.3k 词元累计（约 5-7 条），
    # 不是旧策略固定保留最近 2 回合。
    current = texts[-1]
    assert current.startswith("U%02d" % summary_at)
    retained = [text for text in texts
                if (text.startswith("U") or text.startswith("R")) and text is not current]
    assert 4 <= len(retained) <= 7, (summary_at, len(retained))
    canonical = value(lib.dc_messages(store, b"chat"))
    assert len(canonical) == 2 * summary_at, len(canonical)
    assert all(message["role"] in ("user", "assistant") for message in canonical)
    # 小窗口下默认 64K 余量不能照搬；按消息预算缩放后仍应形成有效阈值并压缩。
    assert lib.dc_add_chat(store, b"small", b"Small window", os.fsencode(work))
    server.summaries.clear()
    small = json.loads(json.dumps(config))
    small["desktop_context"].update(modelLimit=32000, selectedLimit=32000)
    small_raw = json.dumps(small).encode()
    small_turn = None
    for turn in range(1, 7):
        result = value(lib.dc_run(store, b"small", small_raw, ("S%02d" % turn + "s" * 11999).encode(), None))
        assert result["status"] == "completed", (turn, result)
        if server.summaries:
            small_turn = turn
            break
    assert small_turn == 4, small_turn
    # 真实事故形态：会话只有两个 user 回合，旧 retainTurns=2 会保留整段历史而不压缩；
    # DSH 词元保留预算应切出较早原文并生成结构化 checkpoint。
    assert lib.dc_add_chat(store, b"two", b"Two turns", os.fsencode(work))
    server.summaries.clear(); server.primaries.clear(); server.answer_size = 300000
    two = json.loads(json.dumps(config))
    two["desktop_context"].update(modelLimit=262144, selectedLimit=262144)
    two_raw = json.dumps(two).encode()
    big = ("T" * 299999).encode()
    for turn in range(1, 3):
        r = value(lib.dc_run(store, b"two", two_raw, (b"%d" % turn) + big, None))
        assert r["status"] == "completed", (turn, r)
    assert len(server.summaries) == 1, len(server.summaries)
    assert "## Primary Request and Intent" in server.summaries[0]["messages"][-1]["content"]
    two_view = json.dumps(server.primaries[-1]["messages"], ensure_ascii=False)
    assert "Earlier conversation checkpoint" in two_view and "DSH_CHECKPOINT_OK" in two_view
    assert len(value(lib.dc_messages(store, b"two"))) == 4
    # 非法保留比例必须被拒绝（不再静默按旧方法运行）。
    bad = json.loads(json.dumps(config))
    bad["desktop_context"]["retainRatio"] = 0.8
    rejected = value(lib.dc_run(store, b"chat", json.dumps(bad).encode(), b"reject-bad-ratio", None))
    assert rejected["status"] == "failed" and "retainRatio" in rejected["text"], rejected
    lib.dc_close(store)
    server.shutdown()
    print(f"PASS DSH basic compaction triggered at turn {summary_at}, structured checkpoint, "
          f"token-ratio retention ({len(retained)} retained messages), canonical={len(canonical)}")
