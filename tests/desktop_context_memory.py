"""隔离的 macOS 桌面回环测试，验证压缩提交、模型检索和删除。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_context_recent_turns import CHAT, Desktop, encoded
from desktop_fixture_sqlite import connect


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(request)
        last = request["messages"][-1]
        reply = dict(role="assistant", content="收到")
        reason = "stop"
        if (last.get("content") or "").startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
            reply["content"] = '{"facts":[]}'
        elif request.get("tools") and getattr(self.server, "remaining", 0):
            self.server.remaining -= 1
            i = self.server.remaining
            call = dict(name="read_file", arguments=json.dumps(dict(path=f"batch{i}.c")))
            reply.update(content=None, tool_calls=[dict(id=f"batch{i}", type="function", function=call)])
            reason = "tool_calls"
        elif last.get("content") == "read fixture":
            call = dict(name="read_file", arguments='{"path":"fixture.c"}')
            reply.update(content=None, tool_calls=[dict(id="read1", type="function", function=call)])
            reason = "tool_calls"
        if last["role"] == "user" and last["content"].startswith("lookup"):
            call = dict(name="context_search", arguments=json.dumps(self.server.args))
            reply.update(content=None, tool_calls=[dict(id=last["content"], type="function", function=call)])
            reason = "tool_calls"
        body = encoded(dict(choices=[dict(index=0, message=reply, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


requests = []
with tempfile.TemporaryDirectory() as tmp, http.server.HTTPServer(("127.0.0.1", 0), Model) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    state = Path(tmp) / "state"
    state.mkdir(mode=0o700)
    work = Path(tmp) / "work"
    work.mkdir()
    policy = dict(modelLimit=65536, selectedLimit=65536, deploymentLimit=0, outputLimit=512,
                  requestedOutput=128, reserve=128, strategy="recent", automatic=False,
                  threshold=.25, retainTurns=1, summaryOutput=128)
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="noTools", max_tokens=128,
                  desktop_context=policy)
    with Desktop(sys.argv[1], state) as d:
        assert d.lib.dc_add_chat(d.store, CHAT, CHAT, bytes(work))
        sql = connect(state / "conversations.sqlite")
        def count(table):
            return sql.execute(f"SELECT count(*) FROM {table} WHERE chat='chat'").fetchone()[0]

        assert count("compact_memory") == 0
        (work / "fixture.c").write_text("int orchid_init(int value) { return 90871; }\n")
        d.send("read fixture", dict(config, desktop_tools="readOnly"))
        assert "orchid_init" in requests[-1]["messages"][-1]["content"]
        for i in range(3):
            d.send(f"项目代号是兰花-{i}。请保留此决定。\n" + "old text " * 600, config)
        assert count("compact_memory") == 0
        d.send("compact", dict(config, desktop_context=dict(policy, automatic=True,
               modelLimit=4096, selectedLimit=4096)))
        assert count("compact_memory") > 0
        assert all(t["function"]["name"] != "context_search" for t in requests[-1].get("tools", []))

        def lookup(chat, number, **args):
            server.args = args
            cfg = dict(config, desktop_tools="readOnly")
            lib = d.lib
            committed = C.c_int()
            out = d.value(lib.dc_run_message_with_secret(d.store, chat, encoded(cfg),
                f"lookup{number}".encode(), None, b"", None, C.byref(committed)))
            assert out["status"] == "completed", out
            assert "context_search" in [t["function"]["name"] for t in requests[-1]["tools"]]
            last = requests[-1]["messages"][-1]
            assert last["role"] == "tool", last
            return last["content"]

        reads = json.loads(lookup(CHAT, 0, query="orchid_init"))
        assert len(reads) == 1 and reads[0]["role"] == "tool", reads
        assert "fixture.c" in reads[0]["excerpt"] and "90871" not in str(reads)
        hits = json.loads(lookup(CHAT, 1, query="兰花", limit=1))
        assert len(hits) == 1 and hits[0]["role"] == "user" and "兰花" in hits[0]["excerpt"], hits
        assert json.loads(lookup(CHAT, 2, query="%_")) == []
        assert "兰花" not in lookup(CHAT, 3, query="兰花", chat_id="chat")
        assert d.lib.dc_add_chat(d.store, b"other", b"other", bytes(work))
        assert json.loads(lookup(b"other", 4, query="兰花")) == []
        sql.execute("UPDATE compact_memory SET digest='stale' WHERE chat='chat'")
        sql.commit()
        assert json.loads(lookup(CHAT, 5, query="兰花")) == []
        d.lib.dc_delete_chat.argtypes = [C.c_void_p, C.c_char_p]
        assert d.lib.dc_delete_chat(d.store, CHAT)
        for table in ("compact_memory", "compact_sources", "compaction_records", "manual_compactions"):
            assert count(table) == 0
        # 单活动回合没有历史摘要记录，较早的成功回执仍应可检索。
        assert d.lib.dc_add_chat(d.store, CHAT, CHAT, bytes(work))
        for i in range(6):
            (work / f"batch{i}.c").write_text(f"int batch_api_{i}(void) {{ return 90871; }}\n" + "x" * 8000)
        server.remaining = 6
        d.send("active reads", dict(config, desktop_tools="readOnly",
            desktop_context=dict(policy, automatic=True, strategy="semantic", outputLimit=4096)))
        assert server.remaining == 0 and count("compact_memory") > 0
        assert count("compaction_records") == 0
        reads = json.loads(lookup(CHAT, 6, query="batch_api_5"))
        assert reads and "90871" not in str(reads), reads
        sql.close()
    server.shutdown()
print("context memory OK")
