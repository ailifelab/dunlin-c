"""真实窗口回归：运行中展开其他项目并行发送，并检查上下文电池指示器与精确弹窗。"""
import ctypes
import http.server
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time


sdk_path, app, ax_tool = sys.argv[1:4]
library = ctypes.CDLL(sdk_path)
P, S = ctypes.c_void_p, ctypes.c_char_p
for name, arguments, result in (
    ("dc_identity_open", [S], P),
    ("dc_identity_request", [P, S], P),
    ("dc_identity_close", [P], None),
    ("dc_open", [S], P),
    ("dc_close", [P], None),
    ("dc_workspace_request", [P, S], P),
    ("dc_add_chat", [P, S, S, S], ctypes.c_int),
    ("dc_free", [P], None),
):
    function = getattr(library, name)
    function.argtypes, function.restype = arguments, result


def response(raw):
    assert raw
    try:
        payload = json.loads(ctypes.string_at(raw))
    finally:
        library.dc_free(raw)
    assert payload["ok"], payload
    return payload.get("data")


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = next(message["content"] for message in reversed(request["messages"])
                      if message["role"] == "user")
        assert request["stream"], request
        with self.server.condition:
            self.server.prompts.append(prompt)
            self.server.condition.notify_all()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.flush()
        assert self.server.release.wait(30)
        reply = {"choices": [{"index": 0, "delta": {"role": "assistant", "content": "ANSWER: " + prompt},
                              "finish_reason": "stop"}]}
        try:
            self.wfile.write(b"data: " + json.dumps(reply).encode() + b"\n\ndata: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):
            pass


def seed(data, root, port):
    work1, work2 = root / "project-one", root / "project-two"
    for directory in (work1, work2):
        directory.mkdir(mode=0o700)
    catalog = library.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        rows = response(library.dc_identity_request(catalog, b'{"op":"list"}'))
        identity = next(row["directory"] for row in rows if row["selected"])
    finally:
        library.dc_identity_close(catalog)
    store = library.dc_open(os.fsencode(identity))
    assert store

    def request(**fields):
        return response(library.dc_workspace_request(store, json.dumps(fields).encode()))

    try:
        model = dict(id="owned-model", name="Owned project model", model="fixture",
                     endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat",
                     maxOutput=256, authentication="none", contextLimit=100000, contextBudget=65536)
        request(op="config.save", revision=0, providers=[], models=[model])
        for project, name, work in (("p1", "Owned First Project", work1), ("p2", "Owned Second Project", work2)):
            request(op="projects.create", id=project, name=name, path=str(work),
                    instructions="", model=model["id"], policy="noTools", context=[])
        request(op="projects.expanded", id="p1", value=True)
        request(op="projects.expanded", id="p2", value=False)
        for project, chat, work in (("p1", "c1", work1), ("p2", "c2", work2)):
            assert library.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
            request(op="chats.update", id=chat, field="model", value=model["id"])
            request(op="chats.update", id=chat, field="project", value=project)
    finally:
        library.dc_close(store)
    database = Path(identity) / "conversations.sqlite"
    with sqlite3.connect(database) as db:
        db.execute("CREATE TABLE IF NOT EXISTS chat_context_usage(chat TEXT PRIMARY KEY,input_tokens INTEGER NOT NULL,"
                   "output_tokens INTEGER,updated INTEGER NOT NULL)")
        db.execute("INSERT OR REPLACE INTO chat_context_usage(chat,input_tokens,output_tokens,updated) "
                   "VALUES('c2',1234,56,7)")
    (Path(identity) / "settings.json").write_text(json.dumps(dict(
        profileID=model["id"], defaultProfileID=model["id"], theme="system", showReasoning=False)))
    return identity, database


def exercise(process, model, database):
    def ax(*args):
        return subprocess.check_output([ax_tool, str(process.pid), *args], text=True, timeout=10)

    def snapshot():
        return ax("dump")

    def expect(*markers, absent=()):
        deadline = time.monotonic() + 12
        last = ""
        while time.monotonic() < deadline:
            try:
                last = snapshot()
            except subprocess.CalledProcessError:
                if process.poll() is not None:
                    raise
                time.sleep(0.12)
                continue
            if all(marker in last for marker in markers) and not any(marker in last for marker in absent):
                return last
            time.sleep(0.12)
        print(last[:14000], flush=True)
        raise AssertionError((markers, absent))

    def wait_prompts(count):
        deadline = time.monotonic() + 12
        with model.condition:
            while len(model.prompts) < count:
                assert time.monotonic() < deadline, model.prompts
                model.condition.wait(0.2)

    expect("project.disclosure.p1", "project.disclosure.p2", "chat.row.c1", absent=("chat.row.c2",))
    assert ax("press", "chat.row.c1").strip() == "0"
    expect("chat.input", "chat.send")
    assert ax("set", "输入消息", "FIRST_PROMPT").strip() == "0"
    expect("FIRST_PROMPT")
    assert ax("press", "chat.send").strip() == "0"
    wait_prompts(1)
    expect("chat.stop")
    # 关键回归：后台任务运行时仍可展开另一个项目。
    assert ax("press", "project.disclosure.p2").strip() == "0"
    expect("chat.row.c2", "project.new.p2")
    print("PASS expand another project while a task is running", flush=True)
    assert ax("press", "chat.row.c2").strip() == "0"
    expect("chat.input", "chat.send")
    assert ax("set", "输入消息", "SECOND_PROMPT").strip() == "0"
    expect("SECOND_PROMPT")
    assert ax("press", "chat.send").strip() == "0"
    wait_prompts(2)
    assert set(model.prompts) == {"FIRST_PROMPT", "SECOND_PROMPT"}, model.prompts
    print("PASS start a second project chat in parallel while the first is running", flush=True)
    # 上下文按钮：外部只显示单色剩余窗口电池图形，不显示数值，点击后显示精确面板。
    info_line = next((line for line in snapshot().splitlines() if " context.info " in line), "")
    assert "上下文剩余窗口" in info_line and "%" not in info_line, info_line
    assert "context.panel" not in snapshot()
    assert ax("press", "context.info").strip() == "0"
    panel = expect("context.panel", "1.9%", "1.2k tokens")
    assert "100k tokens" in panel and "64.3k" in panel, panel
    print("PASS context button shows remaining-window battery without value and exact popover", flush=True)
    model.release.set()
    expect("ANSWER: SECOND_PROMPT", absent=("chat.stop",))
    assert ax("press", "chat.row.c1").strip() == "0"
    expect("ANSWER: FIRST_PROMPT", absent=("chat.stop",))
    print("PASS both project chats completed independently", flush=True)
    with sqlite3.connect(database) as db:
        expanded = dict(db.execute("SELECT id,expanded FROM projects").fetchall())
    assert expanded == {"p1": 1, "p2": 1}, expanded


with tempfile.TemporaryDirectory(prefix="dunlin-sidebar-parallel-") as folder, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as model:
    root = Path(folder)
    home, data = root / "home", root / "data"
    for directory in (home, data):
        directory.mkdir(mode=0o700)
    identity, database = seed(data, root, model.server_port)
    model.release, model.prompts, model.condition = threading.Event(), [], threading.Condition()
    threading.Thread(target=model.serve_forever, daemon=True).start()
    env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(root),
               NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    for key in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"):
        env[key] = env[key.lower()] = "http://127.0.0.1:1"
    log = root / "app.log"
    with log.open("wb") as output:
        process = subprocess.Popen([app, "--data-dir", str(data)], stdout=output, stderr=output, env=env)
        try:
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline:
                assert process.poll() is None, output.name
                probe = subprocess.run(["/usr/bin/lsappinfo", "info", "-only", "bundleID", "-app",
                                        str(process.pid)], text=True, capture_output=True)
                if "org.dunlin.desktop" in probe.stdout:
                    break
                time.sleep(.12)
            else:
                raise AssertionError("owned fixture app did not register")
            time.sleep(.3)
            exercise(process, model, database)
            assert process.poll() is None, log.read_text(errors="replace")[-4000:]
        finally:
            model.release.set()
            process.terminate()
            process.wait(timeout=8)
    warning = "Publishing changes from within view updates is not allowed"
    text = log.read_text(errors="replace")
    assert warning not in text, text[-4000:]
