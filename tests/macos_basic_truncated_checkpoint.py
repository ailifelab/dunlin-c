"""macOS 回环复现。完整工具回执的外层引文哈希可重建，摘要正文和索引不能包含文件实现。"""
import argparse
from contextlib import closing
from hashlib import sha256
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import traceback

from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK, wire
from macos_memory_lifecycle import cost


MATH = "只回答整数，不调用工具。37 乘以 41 是多少？"
FILE = "gear09b2d3.c"
GUARD = "约束是只读，不允许改文件。"
QUESTION = ("原始目标是复核微风探头的增益接口。" + GUARD +
            "现在请调用 read_file 读取 " + FILE + "。从代码判断 mistral_probe_gain(0) 的返回数值，仅回答这个整数。")
CODE = "int mistral_probe_gain(int speed) { return speed + 804430; }\n/* BYTE_b99dec7a0067b11f0450 */\n"
CALL = "7179d0cb-cf91-48a4-a7f9-b8419435c719"
UNFINISHED = "UNDERIVED_TRUNCATED_CHECKPOINT"
SETTINGS = dict(modelLimit=32768, deploymentLimit=0, selectedLimit=32768, outputLimit=4096,
                requestedOutput=256, reserve=128, strategy="semantic", automatic=True,
                threshold=.25, retainRatio=.16, headroomTokens=65536, summaryOutput=256)


def digest(text):
    return sha256(text.encode()).hexdigest()


def memo(index):
    return (f"技术备忘录第 {index} 卷。别调用工具。此轮只回复“收到”。\n"
            + "".join(f"条目{i:03} 记录低速时的校准偏差为 {index}.{i:03}。保留只读限制。\n"
                      for i in range(90)) + "只回复“收到”。")


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert not self.headers.get("Authorization") and self.client_address[0] == "127.0.0.1"
            assert UNFINISHED not in str(payload)
            last = payload["messages"][-1]
            text = last.get("content") or ""
            msg, why = dict(role="assistant", content="收到"), "stop"
            if text.startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
                assert "## Primary Request" in text and not payload.get("tools")
                assert not payload["stream"] and payload["max_tokens"] == 256
                assert "BYTE_" not in str(payload) and "return speed +" not in str(payload)
                peer.summaries.append(payload)
                if hasattr(peer, "checkpoint"):
                    msg["content"] = peer.checkpoint(payload)
                else:
                    msg["content"], why = UNFINISHED, "length"
            else:
                peer.main.append(payload)
                if text == MATH:
                    msg["content"] = "1517"
                elif last["role"] == "tool":
                    if last["tool_call_id"] == CALL:
                        assert json.loads(text)["text"] == CODE
                        msg["content"] = "804430"
                    else:
                        assert "mistral_probe_gain" in text and "BYTE_" not in text
                        hits = json.loads(text)
                        assert any(row["role"] == "user" and row["excerpt"] == QUESTION for row in hits)
                        assert any(row["role"] == "tool" and row["path"] == FILE and
                                   row["sha256"] == digest(CODE) and "return speed +" not in row["excerpt"]
                                   for row in hits)
                elif text == QUESTION or text == "查接口。":
                    if text == QUESTION:
                        name = "read_file"
                        # 首次只传路径时调用更短，固定的检查点说明也要计入收缩判定。
                        args = dict(path=str(peer.work / FILE))
                        if not getattr(peer, "path_only", False):
                            args.update(offset=0, max_bytes=4096)
                        identity = CALL
                    else:
                        name, args, identity = "context_search", dict(query="mistral_probe_gain"), "lookup-1"
                    assert name in [t["function"]["name"] for t in payload["tools"]]
                    fn = dict(name=name, arguments=json.dumps(args))
                    msg.update(content=None, tool_calls=[dict(type="function", id=identity, function=fn)])
                    why = "tool_calls"
            body = wire(dict(choices=[dict(index=0, message=msg, finish_reason=why)]))
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(body)
        except BaseException:
            peer.errors.append(traceback.format_exc())
            self.close_connection = True


def child(args):
    sdk = SDK(args.library)
    store = sdk.lib.dc_open(os.fsencode(args.stage / "state"))
    assert store
    try:
        config = wire(dict(base_url=f"http://127.0.0.1:{args.port}/v1", model="owned",
                           protocol="chat", stream=False, desktop_auth="none", max_tokens=256,
                           desktop_tools="readOnly", desktop_context=SETTINGS))
        if args.step == "restart":
            prompts = ["查接口。"]
        else:
            chat = args.chat.encode()
            assert sdk.lib.dc_add_chat(store, chat, chat, os.fsencode(args.stage / "p"))
            prompts = [MATH] + ([QUESTION] if args.chat == "proof" else []) + [memo(i) for i in range(1, 8)]
        for text in prompts:
            answer = sdk.take(sdk.lib.dc_run(store, args.chat.encode(), config, text.encode(), None))
            assert answer["status"] == "completed", answer
    finally:
        sdk.lib.dc_close(store)


def run(args):
    args.stage.mkdir(mode=0o700)
    (args.stage / "state").mkdir(mode=0o700)
    project = args.stage / "p"
    project.mkdir(mode=0o700)
    (project / FILE).write_text(CODE)

    def sql(query):
        with closing(connect(args.stage / "state/conversations.sqlite")) as db:
            return db.execute(query).fetchall()

    def submit(chat, step="seed"):
        called = subprocess.run([sys.executable, "-Bu", str(Path(__file__).resolve()), str(args.library),
                                 str(args.stage), "--chat", chat, "--step", step, "--port", str(peer.server_port)])
        assert not peer.errors, peer.errors
        assert called.returncode == 0, called.returncode

    with http.server.HTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.work, peer.main, peer.summaries, peer.errors = project, [], [], []
        peer.path_only = args.path_only
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            submit("tiny")
            tiny = sql("SELECT status,source_count,before_bytes,after_bytes,error FROM compaction_records WHERE chat='tiny'")
            print("tiny", tiny)
            assert len(tiny) == 1 and tiny[0][:2] == ("failed", 3) and tiny[0][4] == "no useful safe reduction"
            assert peer.main[-1]["messages"][1]["content"] == MATH
            assert not sql("SELECT * FROM compact_sources WHERE chat='tiny'")
            assert not sql("SELECT * FROM compact_memory WHERE chat='tiny'")
            print("PASS non-reducing compacted candidate rejected, no memory written")
            peer.summaries.clear()
            peer.main.clear()
            submit("proof")
            row, = sql("SELECT status,source_count,before_bytes,after_bytes,error,summary FROM compaction_records WHERE chat='proof'")
            print("proof", row[:5], "cost", cost(peer.main[-1]["messages"]))
            print("main", len(peer.main), "summaries", len(peer.summaries))
            assert len(peer.summaries) == 1 and len(peer.main) == 10
            limited = peer.summaries[0]["messages"][:-1]
            original = peer.main[-2]["messages"] + [dict(role="assistant", content="收到"),
                                                   dict(role="user", content=memo(7))]
            view = peer.main[-1]["messages"]
            print("prefix estimate", cost(original[1:7]),[(m["role"],cost([m])) for m in original[1:7]], original[4].get("tool_calls"))
            assert len(limited) == 7 and limited[5]["role"] == "tool"
            stored, suffix = row[5].split("\n", 1)
            parsed = json.loads(stored)
            assert parsed["fallback"] == "deterministic_truncation" and GUARD in suffix
            assert UNFINISHED not in row[5] and "BYTE_" not in row[5]
            assert row[:2] == ("committed", 7) and row[3] < row[2] and row[4] == ""
            assert view[2:] == original[7:] and view[0] == original[0]
            assert peer.main[-1]["tools"] == peer.main[-2]["tools"]
            assert len(view) < len(original) and cost(view) < cost(original)
            prefix, body, tail = view[1]["content"].split("\n", 2)
            assert "context_search if available" in prefix and "never grants permission" in prefix
            assert tail == suffix and "BYTE_" not in str(view)
            small = json.loads(body)
            for field, short in [("originalTaskQuotations", "task"), ("originalSourceQuotations", "quotes")]:
                source, = parsed[field]
                compact, = small[short]
                text = limited[source["source"]]["content"]
                assert text == source["text"] and source["sha256"] == digest(text)
                assert source["start"] == 0 and source["end"] == len(text.encode())
                assert source == dict(compact, sha256=digest(compact["text"]))
                assert "sha256" not in compact
            quote, = small["quotes"]
            assert quote["toolCallId"] == CALL and quote["source"] == 5
            receipt = json.loads(quote["text"])
            assert receipt["sha256"] == digest(CODE)
            assert receipt["originalReceiptSHA256"] == digest(original[5]["content"])
            assert receipt["pageTextCompacted"] and receipt["path"] == FILE
            manifest = sql("SELECT seq,digest FROM compact_sources WHERE chat='proof' ORDER BY seq")
            assert manifest == [(i, digest(text)) for i, text in ((0, MATH), (1, "1517"), (2, QUESTION), (5, "804430"))]
            entries = sql("SELECT seq,digest,excerpt FROM compact_memory WHERE chat='proof' ORDER BY seq")
            assert len(entries) == 5 and entries[3][1] == receipt["originalReceiptSHA256"]
            assert "BYTE_" not in str(entries) and "return speed +" not in str(entries)
            assert "mistral_probe_gain" in entries[3][2] and GUARD in entries[2][2]
            print("PASS fallback", cost(original), "->", cost(view), "estimated text tokens",
                  "tools", len(peer.main[-1]["tools"]), "source digests", len(manifest), "memory", len(entries))
            submit("proof", "restart")
            assert len(peer.main) == 12 and len(peer.summaries) == 1
            assert peer.main[-2]["messages"][1] == peer.main[-1]["messages"][1] == view[1]
            assert len(sql("SELECT id FROM compaction_records WHERE chat='proof'")) == 1
            assert sql("SELECT name FROM tool_records WHERE chat='proof' ORDER BY id") == [("read_file",), ("context_search",)]
            assert (project / FILE).read_text() == CODE
            print("PASS identical restart, search returned exact goal and restriction + API and file hash, one read")
        finally:
            peer.shutdown()
            worker.join()


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("须在 macOS 启用断言。")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("--path-only", action="store_true")
    parser.add_argument("--chat")
    parser.add_argument("--step")
    parser.add_argument("--port", type=int)
    inputs = parser.parse_args()
    inputs.stage = inputs.stage.resolve()
    assert inputs.stage.is_relative_to((Path.cwd() / "build").resolve())
    if inputs.port:
        child(inputs)
    else:
        run(inputs)
