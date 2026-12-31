"""通过独立的 MLX Chat 和 llama.cpp Responses 本地推理服务验收签名应用的模型切换。"""
from contextlib import contextmanager
from functools import partial
import hashlib
import http.client
import http.server
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import threading
import time
import traceback
from unittest.mock import patch

import macos_model_live as mlx
from macos_command_product import project
from macos_copilot_live import Copilot, configure

server = mlx.server
cpp = Path(os.environ["CPP"]).resolve(strict=True)
weights = Path(os.environ["GGUF"]).resolve(strict=True)
alias = "qwen-17-local"
chat = "project-request"


class Local(http.client.HTTPConnection):
    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(120)
        self.sock.connect(str(service_path))


class Passthrough(http.server.BaseHTTPRequestHandler):
    # Unix 套接字仅存在于本次私有目录。转发原始 JSON 及 SSE 字节，不转换协议或改写推理结果。
    def do_POST(self):
        peer = self.server
        if (self.client_address[0] != "127.0.0.1" or self.path != "/v1/responses"
                or self.headers.get("Origin") or self.headers.get("Authorization")):
            return self.send_error(403)
        length = int(self.headers.get("Content-Length", 0))
        if not 0 < length < 1024*1024:
            return self.send_error(413)
        data = self.rfile.read(length)
        request = json.loads(data)
        if request.get("model") != alias:
            return self.send_error(403)
        peer.requests.append(request)
        index = len(peer.requests)
        assert index < 20
        (logs / f"responses-{index}.json").write_bytes(data)
        print("RESPONSES", index, len(data), request.get("stream"), request.get("reasoning"),
              str(request["input"][-1])[:180], flush=True)
        back = Local("localhost")
        try:
            back.request("POST", self.path, data, {"Content-Type":"application/json", "Accept":self.headers.get("Accept","*/*")})
            r = back.getresponse()
            self.send_response(r.status)
            self.send_header("Content-Type", r.getheader("Content-Type"))
            self.send_header("Connection", "close")
            self.end_headers()
            with (logs / f"responses-{index}.body").open("xb") as sink:
                while block := r.read1(16384):
                    sink.write(block)
                    self.wfile.write(block)
                    self.wfile.flush()
            print("HTTP", r.status, r.getheader("Content-Type"), flush=True)
        except Exception:
            peer.failures.append(traceback.format_exc())
            print(peer.failures[-1], flush=True)
            raise
        finally:
            back.close()


@contextmanager
def inference():
    assert not os.path.lexists(service_path)
    socket_id = None
    clean = {k:v for k,v in os.environ.items() if not k.startswith(("LLAMA_", "GGML_", "HF_TOKEN", "OPENAI_"))}
    cmd = [str(cpp), "-m", str(weights), "--alias", alias, "--host", service_path.name,
           "--offline", "--no-webui", "--no-ui-mcp-proxy", "--temp", "0", "--seed", "13",
           "--parallel", "1", "--ctx-size", "32768", "--reasoning", "on", "--reasoning-budget", "180"]
    with (logs / "llama.log").open("xb") as log, http.server.ThreadingHTTPServer(("127.0.0.1", 0), Passthrough) as httpd:
        child = subprocess.Popen(cmd, cwd=service_path.parent, env=clean, stdout=log, stderr=log)
        httpd.requests, httpd.failures = [], []
        worker = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval":.1}, daemon=True)
        worker.start()
        try:
            end = time.monotonic()+90
            while time.monotonic() < end:
                assert child.poll() is None, child.returncode
                check = Local("localhost")
                try:
                    check.request("GET", "/health")
                    response = check.getresponse()
                    if response.status == 200 and json.loads(response.read()).get("status") == "ok":
                        socket_id = service_path.lstat()
                        break
                except (FileNotFoundError,ConnectionError):
                    pass
                finally:
                    check.close()
                time.sleep(.15)
            else:
                raise AssertionError("本地模型未就绪")
            print("READY", child.pid, service_path, flush=True)
            yield httpd
            assert not httpd.failures, httpd.failures
        finally:
            httpd.shutdown()
            worker.join()
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=12)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
            # 复用验收项目时只清理本次进程已确认且未被替换的套接字。
            if socket_id and service_path.is_socket() and os.path.samestat(socket_id, service_path.lstat()):
                service_path.unlink()
            print("SERVER EXIT", child.returncode, flush=True)


def press(app, label):
    view = app.expect(label, limit=12)
    choices = [line for line in view.splitlines() if label in line and "AXButton" in line]
    print("PRESS", label, str(choices)[:180], flush=True)
    if len(choices) == 1:
        assert app.run("press", "#"+choices[0].split(" ")[0]) == "0"
    else:
        assert app.run("press", label) == "0"


def test(case, peer):
    def add_model(store, call):
        current = call("config.list")
        revision = getattr(case, "revision", 1)
        assert len(current["providers"]) == len(current["models"]) == 1 and current["revision"] == revision
        preset = dict(endpoint=f"http://127.0.0.1:{peer.server_port}/v1", authentication="none", protocolName="responses")
        provider = dict(preset, id="cpplocal", name="OfflineCPP", routeID="localcpp")
        model = dict(preset, id="reasoned", name="Qwen17Rsp", model=alias, providerID="cpplocal", contextLimit=32768,
                     contextBudget=32768, maxOutput=768, chatVisible=True, reasoningCapabilities=["levels"], reasoningEffort="low")
        assert call("config.save", providers=current["providers"]+[provider], models=current["models"]+[model],
                    revision=revision)["revision"] == revision + 1
    configure(case, add_model)
    app = Copilot(case, gui, ax, logs)
    token = "LARK" + secrets.token_hex(7)
    with (case.work / "beacon.txt").open("x") as stream:
        stream.write(token + "\n")
    prior = case.query("SELECT name,arguments,stage,outcome,grant_id FROM tool_records ORDER BY id")
    assert hasattr(case, "session") or not prior
    with app.opened():
        app.send("心算 53 乘以 17。只给出整数，不要调用工具。", chat)
        app.finish("901", 90)
        assert len(case.requests) == 1 and not peer.requests
        press(app, "model.switch")
        press(app, "OfflineCPP")
        app.expect("Qwen17Rsp", "model.quick.apply")
        press(app, "model.quick.apply")
        view = app.expect("Qwen17Rsp", absent=("model.quick.apply",), limit=16)
        if "model.switch.apply" in view:
            press(app, "model.switch.apply")
        app.expect("Qwen17Rsp", "chat.send", absent=("model.switch.review", "model.quick.apply"))
        app.send("沿用上一条的结果，再加上 73。只输出最后的整数，不调用工具。", chat)
        end=time.monotonic()+120
        while time.monotonic()<end:
            if peer.requests and not case.read("chat.progress",chat=chat)["active"]:
                break
            time.sleep(.24)
        status=case.read("chat.progress",chat=chat)
        assert status["runStatus"]=="completed", (status["runStatus"],app.dump("未完成|错误|重试|失败"))
        app.finish("974", 120)
        assert len(peer.requests) == 1 and len(case.requests) == 1
        expected = peer.requests[0]
        assert expected["stream"] and "901" in str(expected["input"])
        events = [json.loads(line[6:]) for line in (logs/"responses-1.body").read_bytes().splitlines()
                  if line.startswith(b"data: {")]
        print("EVENTS", [e["type"] for e in events if "delta" not in e["type"]], flush=True)
        assert events[-1]["type"] == "response.completed"
        assert any(e["type"] == "response.output_text.delta" for e in events)
        if mode in ("action","manual"):
            app.send("Use the shell function to inspect the file beacon.txt in this project. "
                     "Call the tool once with the one argument command set to cat beacon.txt. "
                     "After receiving the tool result, tell me the actual unique code inside the file. "
                     "Do not print the command itself. This is a synchronous call. Do not call any "
                     "other tool or create a task list. Only return the unique code to the user.", chat)
            end = time.monotonic()+90
            while time.monotonic() < end:
                view = app.run("dump")
                if "approval.allowOnce" in view or "chat.review.show" in view:
                    app.review("cat beacon.txt", timeout=30)
                    break
                if token in view and "chat.stop" not in view:
                    break
                if len(peer.requests)>1 and "chat.stop" not in view and not case.read("chat.progress",chat=chat)["active"]:
                    break
                time.sleep(.24)
            app.finish(token, 120 if "approval.allowOnce" in view or "chat.review.show" in view else 10)
            assert len(peer.requests) == 3 and token not in str(peer.requests[1])
            assert token in str(peer.requests[2]) and len(case.requests) == 1
            tools = case.query("SELECT name,arguments,stage,outcome,grant_id FROM tool_records ORDER BY id")
            assert tools[:len(prior)] == prior
            tools = tools[len(prior):]
            print("TOOLS", tools, flush=True)
            assert len(tools) == 1 and tools[0][0] == "shell" and tools[0][2:4] == ("committed", "completed")
            assert json.loads(tools[0][1]) == {"command":"cat beacon.txt"}
            assert (case.work / "beacon.txt").read_text() == token+"\n"
            grants = case.read("grants.list",chat=chat)
            print("GRANTS",len(grants))
            if grants:
                assert len(grants)==1 and grants[0]["allowed"] and grants[0]["id"] == tools[0][4]
            if mode == "manual":
                command = "printf copper > ticket.txt"
                ticket = case.work / "ticket.txt"
                assert not ticket.exists() and not grants
                app.send("Use the shell function once to create a new file ticket.txt in this project. "
                         "The only argument must be command, set to printf copper > ticket.txt . "
                         "Wait for the shell result, then return the number corresponding to the exit code. "
                         "Do not call any other tool or create a task list.", chat)
                app.review(command, timeout=80)
                app.expect("chat.send", absent=("chat.stop","approval.allowOnce"),limit=100)
                progress=case.read("chat.progress",chat=chat)
                assert not progress["active"] and progress["runStatus"]=="completed", progress
                assert len(peer.requests)==5 and ticket.read_bytes()==b"copper"
                rows=case.query("SELECT name,arguments,stage,outcome,grant_id FROM tool_records ORDER BY id")
                assert rows[:len(prior)] == prior
                rows = rows[len(prior):]
                only,=case.read("grants.list",chat=chat)
                assert rows[:-1]==tools and rows[-1][0]=="shell"
                assert rows[-1][2:]==("committed","completed",only["id"])
                assert json.loads(rows[-1][1])==json.loads(only["arguments"])=={"command":command}
                assert only["allowed"] and only["tool"]=="shell"
                assert only["argsHash"]==hashlib.sha256(only["arguments"].encode()).hexdigest()
                print("REVIEWED",rows[-1],only["argsHash"],flush=True)
                assert peer.requests[-1]["input"][-1]["type"]=="function_call_output"
                assert "exit_code=0" in str(peer.requests[-1]["input"][-1])
        print("PASS model switch", mode, "actual MLX Chat -> llama.cpp Responses", flush=True)


def run(host, port, provider):
    with patch.object(sys, "argv", original):
        provider._model_map["local"] = str(mlx.checkpoint)
        generator = server.ResponseGenerator(provider, server.LRUPromptCache(1))
        try:
            with project(label, 32768, peer=partial(mlx.Record, generator)) as case:
                with inference() as peer:
                    test(case, peer)
        finally:
            generator.stop_and_join()


if __name__ == "__main__":
    cli, sdk, gui, ax, root, logs = [Path(x).resolve() for x in sys.argv[1:7]]
    mode = sys.argv[7]
    label = root.name
    if len(sys.argv) == 9:
        from macos_acceptance_project import single_project as project
        label = chat = sys.argv[8]
        assert label.startswith("switch-")
    assert mode in ("qa","action","manual")
    os.environ["DUNLIN_COMMAND_KEEP"] = str(root)
    os.umask(0o077)
    mlx.checkpoint = Path("build/mac-live/model/qwen").resolve(strict=True)
    for path, wanted in ((weights,"061b54daade076b5d3362dac252678d17da8c68f07560be70818cace6590cb1a"),
                         (mlx.checkpoint / "model.safetensors", mlx.weights)):
        with path.open("rb") as stream:
            assert hashlib.file_digest(stream,"sha256").hexdigest() == wanted
    logs.mkdir(mode=0o700)
    mlx.output = logs
    service_path = root/f"service-{os.getpid()}.sock"
    assert len(os.fsencode(service_path)) < 103
    original = sys.argv.copy()
    with patch.object(server, "run", run), patch.object(sys, "argv",
            [sys.argv[0], "--model", str(mlx.checkpoint), "--host", "127.0.0.1", "--temp", "0"]):
        server.main()
