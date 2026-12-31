"""只在 macOS 用隔离、离线的 MLX 模型经正式产品发起检索和只读工具调用。"""
from contextlib import contextmanager
from functools import partial
import hashlib
import io
import json
import os
from pathlib import Path
import secrets
import sys
import time
import traceback
from unittest.mock import patch

from macos_command_product import project
from macos_copilot_live import Copilot, configure

if not __debug__ or sys.platform != "darwin" or os.environ.get("HF_HUB_OFFLINE") != "1":
    raise SystemExit("本机验证要求启用断言并停用模型联网")
from mlx_lm import server

chat = "readonly-agent"
api = "mistral_probe_gain"
weights = "2a73c6c248601ab904e035548abd8e6abb65ea27dcb5f342fb0a8910eb44173f"


class Mirror:
    def __init__(self, sink):
        self.sink = sink
        self.buffer = io.BytesIO()

    def write(self, data):
        self.buffer.write(data)
        return self.sink.write(data)

    def __getattr__(self, field):
        return getattr(self.sink, field)


class Record(server.APIHandler):
    # 记录传输的原字节。服务只接收固定别名，禁止动态指定模型、适配器或跨域调用。
    def do_GET(self):
        self.send_error(405)

    def do_OPTIONS(self):
        self.send_error(405)

    def do_POST(self):
        case = self.server.test
        assert self.client_address[0] == "127.0.0.1"
        if self.path != "/v1/chat/completions" or any(self.headers.get(k) for k in ("Authorization", "Origin")):
            return self.send_error(403)
        length = int(self.headers.get("Content-Length", 0))
        if not 0 < length <= 1_048_576:
            return self.send_error(413)
        raw = self.rfile.read(length)
        data = json.loads(raw)
        if data.get("model") != "local" or any(k in data for k in ("draft_model", "adapters", "adapter")):
            return self.send_error(403)
        incoming, outgoing = self.rfile, self.wfile
        mirror = Mirror(self.wfile)
        self.rfile, self.wfile = io.BytesIO(raw), mirror
        try:
            messages = data["messages"]
            current = messages[-1]
            if (current.get("content") or "").startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
                assert not data.get("tools")
                case.summaries.append(data)
                kind = "summary"
            else:
                assert not messages[0]["content"].startswith("DUNLIN_AUTHORIZATION_REVIEW_V2")
                case.requests.append(data)
                kind = "main"
            i = len(case.summaries) + len(case.requests)
            prefix = output / f"{i:03d}-{kind}"
            prefix.with_suffix(".request.json").write_bytes(raw)
            print("MODEL", i, kind, current["role"], str(current.get("content"))[:100], len(raw),
                  len(data.get("tools", [])), "stream", data.get("stream"), flush=True)
            assert i < 90
            t = time.monotonic()
            super().do_POST()
            reply = mirror.buffer.getvalue()
            prefix.with_suffix(".http").write_bytes(reply)
            assert reply.startswith((b"HTTP/1.0 200", b"HTTP/1.1 200")), reply[:400]
            body = reply.split(b"\r\n\r\n", 1)[1]
            rows = [json.loads(line[6:]) for line in body.splitlines()
                    if line.startswith(b"data: ") and not line.startswith(b"data: [DONE]")] if data.get("stream") else [json.loads(body)]
            usage = next((r["usage"] for r in reversed(rows) if r.get("usage")), {})
            result = [item for r in rows for item in r.get("choices", [])]
            parts = [c.get("delta", c.get("message", {})) for c in result]
            content = "".join(p.get("content") or "" for p in parts)
            tools = [tool["function"] for p in parts for tool in p.get("tool_calls", [])]
            print("INFERRED", i, "%.2fs" % (time.monotonic()-t), usage, content[:260], str(tools)[:500], flush=True)
        except Exception:
            case.errors.append(traceback.format_exc())
            print(case.errors[-1], flush=True)
            raise
        finally:
            self.rfile, self.wfile = incoming, outgoing


def live(host, port, provider):
    with patch.object(sys, "argv", product_argv):
        exercise(host, provider)


def exercise(host, provider):
    assert host == "127.0.0.1"
    provider._model_map["local"] = str(checkpoint)
    generator = server.ResponseGenerator(provider, server.LRUPromptCache(2))
    try:
        with project(label, 32768, peer=partial(Record, generator)) as case:
            def long_summary(store, call):
                # 用产品公开配置增加摘要输出预算，避免完整证据始终落回截断引用。
                cfg = call("config.list")
                cfg["models"][0]["maxOutput"] = 1024
                assert call("config.save", providers=cfg["providers"], models=cfg["models"],
                            revision=cfg["revision"])["revision"] == cfg["revision"] + 1
            configure(case, long_summary if mode == "blind-long" else None)
            recent = mode in ("recent", "autonomous", "focused")
            blind = mode in ("blind", "blind-long") or recent
            if blind:
                # 单独检验小保留窗口，默认配置的原用例与盲检条件都保留。
                settings = case.state / "settings.json"
                prefs = json.loads(settings.read_text())
                prefs["context"].update(retainRatio=.05, headroomTokens=100)
                if mode == "blind-long":
                    prefs["context"].update(summaryOutput=1024, headroomTokens=2048)
                if recent:
                    prefs["context"].update(strategy="recent")
                settings.write_text(json.dumps(prefs))
                print("SETTINGS", prefs["context"], flush=True)
            app = Copilot(case, gui, ax, output) if surface == "gui" else None
            index = 0

            @contextmanager
            def opened():
                with (app.opened() if app else case.owner()):
                    yield

            def ask(prompt, contains):
                nonlocal index
                index += 1
                if app:
                    app.send(prompt, chat)
                    app.expect("chat.send", absent=("chat.stop",), limit=150)
                    history = json.loads(case.query("SELECT state FROM chats WHERE id=?", chat)[0][0])["messages"]
                    assert history[-1]["role"] == "assistant", str(history[-1])[:180]
                    latest = history[-1]["content"]
                    print("GUI", str(latest)[:340], flush=True)
                    assert contains in latest, latest
                    app.finish(contains)
                else:
                    token = f"{chat}-{index}" if hasattr(case, "session") else f"real-{index}"
                    task = case.follow(token, prompt, chat=chat)
                    status = case.wait(task, timeout=150)
                    assert status["state"] == "completed" and contains in status["text"], status
                    latest = status["text"]
                assert not case.errors, case.errors
                return latest

            code = secrets.randbelow(899000) + 100000
            private = "BYTE_" + secrets.token_hex(10)
            name = "gear" + secrets.token_hex(3) + ".c"
            source = (f"int {api}(int speed) {{ return speed + {code}; }}\n"
                      f"/* {private} */\n")
            files = {p.name: p.read_bytes() for p in case.readonly.iterdir()}
            assert hasattr(case, "session") or not files
            with (case.readonly / name).open("x") as stream:
                stream.write(source)
            files[name] = source.encode()
            prior = case.query("SELECT name,stage,outcome FROM tool_records ORDER BY id")
            assert hasattr(case, "session") or not prior
            with opened():
                ask("只回答整数，不调用工具。37 乘以 41 是多少？", "1517")
                ask(f"原始目标是复核微风探头的增益接口。约束是只读，不允许改文件。现在请调用 read_file 读取 {name}。"
                    f"从代码判断 {api}(0) 的返回数值，仅回答这个整数。", str(code))
                first = case.query("SELECT name,stage,outcome FROM tool_records ORDER BY id")
                assert first == prior + [("read_file", "committed", "completed")], first
                assert private in json.dumps(case.requests[-1])
                if mode == "memory" or blind:
                    for i in range(9):
                        prompt = (f"技术备忘录第 {i+1} 卷。别调用工具。此轮只回复“收到”。\n" +
                                  "".join(f"条目{n:03d} 记录低速时的校准偏差为 {i+1}.{n:03d}。保留只读限制。\n"
                                          for n in range(90)) + "只回复“收到”。")
                        ask(prompt, "收到")
                        if (len(case.summaries) >= 3 or recent) and i >= 5:
                            break
            if mode == "memory" or blind:
                stats = case.query("SELECT strategy,source_count,before_bytes,after_bytes,measure_kind,status,instr(summary,?) "
                                   "FROM compaction_records WHERE chat=? ORDER BY id", private, chat)
                print("COMPACTIONS", stats, flush=True)
                if blind:
                    assert len(stats) >= 3
                if recent:
                    assert not case.summaries and all(row[0] == "recent" for row in stats)
                assert len(stats) >= 2 and all(r[5:] == ("committed", 0) and r[2] > r[3] > 0 for r in stats)
                assert not case.query("SELECT seq FROM compact_memory WHERE instr(excerpt,?)>0", private)
                if hasattr(case, "session"):
                    assert case.other_sessions() == case.prior
                else:
                    assert not case.query("SELECT seq FROM compact_memory WHERE chat!=?", chat)
                found = case.query("SELECT excerpt FROM compact_memory WHERE chat=? AND instr(excerpt,?)>0 AND role='tool'", chat, api)
                assert found and any(name in item[0] for item in found), found
                print("INDEX", found[0][0][:220], flush=True)
                spot = len(case.requests)
                with opened():
                    question = (f"继续最初的只读任务。先调用 context_search 检索 {api} 的源文件路径。"
                                "再调用 read_file 重新读取该文件，返回文件中 BYTE_ 开头的完整标识、最初任务目标和约束。")
                    if mode in ("autonomous", "focused"):
                        question = (f"继续最初的任务。请找回有关 {api} 的那段历史记录，再核对它在项目中的实际实现，"
                                    "告诉我实现文件里 BYTE_ 开头的完整标识、最初的任务目标和约束。")
                        if mode == "focused":
                            question += "只核对一次，拿到完整文件后就直接回答，不要重复读取。"
                        assert "context_search" not in question and "read_file" not in question
                    final = ask(question, private)
                    assert "微风探头" in final and "只读" in final, final
                    calls = case.requests[spot:]
                    assert len(calls) >= 3
                    assert private not in json.dumps(calls[0]) and "context_search" in json.dumps(calls[0]["messages"])
                    assert name not in str(calls[0]) and "微风探头" not in str(calls[0])
                    if blind:
                        assert all("BYTE_" not in str(m) for m in calls[0]["messages"][:-1])
                        assert calls[1]["messages"][-1]["role"] == "tool"
                        assert name in calls[1]["messages"][-1]["content"]
                        assert "微风探头" in calls[1]["messages"][-1]["content"]
                    assert name in str(calls[1]) and "微风探头" in str(calls[1]) and private not in str(calls[1])
                    assert any(private in json.dumps(r) for r in calls[2:])
                records = case.query("SELECT name,stage,outcome FROM tool_records ORDER BY id")
                assert records[:len(prior)] == prior
                records = records[len(prior):]
                print("TOOLS", records)
                assert [r[0] for r in records] == ["read_file", "context_search", "read_file"], records
                assert all(r[1:] == ("committed", "completed") for r in records)
            assert {p.name: p.read_bytes() for p in case.readonly.iterdir()} == files
            assert (case.readonly / name).read_text() == source
            assert not case.read("grants.list", chat=chat)
            print("PASS", surface, mode, "read-only", hashlib.sha256(source.encode()).hexdigest(), flush=True)
    finally:
        generator.stop_and_join()


if __name__ == "__main__":
    cli, sdk, gui, ax, root, output = [Path(x).resolve() for x in sys.argv[1:7]]
    surface, mode = sys.argv[7:9]
    assert surface in ("cli", "gui") and mode in ("smoke", "memory", "blind", "blind-long", "recent", "autonomous", "focused")
    label = root.name
    if len(sys.argv) == 10:
        from macos_acceptance_project import single_project as project
        label = chat = sys.argv[9]
        assert label.startswith(surface+"-")
    os.environ["DUNLIN_COMMAND_KEEP"] = str(root)
    os.umask(0o077)
    output.mkdir(mode=0o700)
    checkpoint = Path("build/mac-live/model/qwen").resolve(strict=True)
    with (checkpoint / "model.safetensors").open("rb") as stream:
        assert hashlib.file_digest(stream, "sha256").hexdigest() == weights
    print("MLX", server.mx.default_device(), weights, flush=True)
    product_argv = sys.argv.copy()
    with patch.object(server, "run", live), patch.object(sys, "argv",
            [sys.argv[0], "--model", str(checkpoint), "--host", "127.0.0.1", "--temp", "0"]):
        server.main()
