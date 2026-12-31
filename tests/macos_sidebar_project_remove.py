#!/usr/bin/env python3
"""真实窗口回归：一个项目任务运行时仍可移除另一个没有运行中聊天的项目。"""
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

sdk_path, app, ax_tool, menu_tool = sys.argv[1:5]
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
    works = {}
    for project in ("p1", "p2", "p3"):
        work = root / project
        work.mkdir(mode=0o700)
        works[project] = work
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
        for project, name in (("p1", "Owned Running Project"), ("p2", "Owned Removable Project"),
                              ("p3", "Owned Kept Project")):
            request(op="projects.create", id=project, name=name, path=str(works[project]),
                    instructions="", model=model["id"], policy="noTools", context=[])
        request(op="projects.expanded", id="p1", value=True)
        request(op="projects.expanded", id="p2", value=True)
        request(op="projects.expanded", id="p3", value=False)
        for project, chat in (("p1", "c1"), ("p2", "c2"), ("p3", "c3")):
            assert library.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(works[project]))
            request(op="chats.update", id=chat, field="model", value=model["id"])
            request(op="chats.update", id=chat, field="project", value=project)
    finally:
        library.dc_close(store)
    database = Path(identity) / "conversations.sqlite"
    (Path(identity) / "settings.json").write_text(json.dumps(dict(
        profileID=model["id"], defaultProfileID=model["id"], theme="system", showReasoning=False)))
    return identity, database


def exercise(process, model, database, menu_tool):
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

    def query(statement):
        with sqlite3.connect(database) as db:
            return db.execute(statement).fetchall()

    expect("project.home.p1", "project.home.p2", "project.home.p3", "chat.row.c1")
    assert ax("press", "chat.row.c1").strip() == "0"
    expect("chat.input", "chat.send")
    assert ax("set", "输入消息", "FIRST_PROMPT").strip() == "0"
    expect("FIRST_PROMPT")
    assert ax("press", "chat.send").strip() == "0"
    wait_prompts(1)
    expect("chat.stop")
    # 关键回归：p1 任务运行中，从侧栏项目菜单移除没有运行聊天的 p2。
    menu = subprocess.run([menu_tool, str(process.pid), "showmenu", "project.home.p2", "移除项目…"],
                          text=True, capture_output=True, timeout=10)
    assert menu.returncode == 0 and "item enabled=true" in menu.stdout, (menu.returncode, menu.stdout, menu.stderr)
    expect("project.remove.confirm", "project.remove.cancel")
    assert ax("press", "project.remove.confirm").strip() == "0"
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        if query("SELECT id FROM projects ORDER BY id") == [("p1",), ("p3",)]:
            break
        time.sleep(0.12)
    else:
        raise AssertionError(query("SELECT id FROM projects"))
    expect(absent=("project.home.p2", "chat.row.c2"))
    assert query("SELECT chat,project FROM chat_properties ORDER BY chat") == [("c1", "p1"), ("c3", "p3")]
    assert query("SELECT id FROM chats ORDER BY id") == [("c1",), ("c3",)]
    assert process.poll() is None
    print("PASS remove idle project from sidebar while another project task is running", flush=True)
    # 移除项目会回到项目页；重新打开仍在运行的原聊天，确认任务未被打断。
    expect("chat.row.c1")
    assert ax("press", "chat.row.c1").strip() == "0"
    expect("chat.input", "chat.stop")
    model.release.set()
    expect("ANSWER: FIRST_PROMPT", absent=("chat.stop",))
    print("PASS running project chat continues and completes after other project removal", flush=True)


with tempfile.TemporaryDirectory(prefix="dunlin-sidebar-project-remove-") as folder, \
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
            exercise(process, model, database, menu_tool)
            assert process.poll() is None, log.read_text(errors="replace")[-4000:]
        finally:
            model.release.set()
            process.terminate()
            process.wait(timeout=8)
    text = log.read_text(errors="replace")
    assert "Publishing changes from within view updates is not allowed" not in text, text[-4000:]
