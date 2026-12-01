"""Exercise provider SSE token usage in the native trajectory on owned data."""
import http.server
import json
import os
from pathlib import Path
import re
import signal
import sqlite3
import subprocess
import sys
import threading
import time

from desktop_skill_draft_management import SDK


PROMPT = "Owned trajectory token smoke prompt"
ANSWER = "Owned trajectory token smoke reply"
COUNTS = {"prompt_tokens": 1024, "completion_tokens": 25, "total_tokens": 1049}


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if (
            self.path != "/v1/chat/completions"
            or request.get("model") != "trajectory-fixture"
            or not request.get("stream")
            or not any(row.get("content") == PROMPT for row in request["messages"])
        ):
            self.send_error(400)
            return
        self.server.accepted += 1
        frames = [
            b"data: " + json.dumps(frame).encode() + b"\n\n"
            for frame in (
                {"choices": [{"index": 0, "delta": {"role": "assistant", "content": ANSWER}, "finish_reason": None}]},
                {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                {"choices": [], "usage": COUNTS},
            )
        ]
        remainder = b"".join(frames[1:]) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(frames[0]) + len(remainder)))
        self.end_headers()
        self.wfile.write(frames[0])
        self.wfile.flush()
        if self.server.release_usage.wait(20):
            self.wfile.write(remainder)


def wait(predicate, label):
    until = time.monotonic() + 12
    while time.monotonic() < until:
        result = predicate()
        if result:
            return result
        time.sleep(0.15)
    raise AssertionError(label)


def seed(sdk_path, data, endpoint):
    sdk = SDK(sdk_path)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        sdk.get(store, "config.save", revision=0, providers=[], models=[dict(
            id="owned-model", name="Owned fixture model", endpoint=endpoint, model="trajectory-fixture",
            protocolName="chat", authentication="none", maxOutput=128
        )])
        assert sdk.lib.dc_add_chat(store, b"owned-trajectory", b"Owned trajectory fixture", b"")
        sdk.get(store, "chats.update", id="owned-trajectory", field="model", value="owned-model")
        sdk.get(store, "trace.config", enabled=True, capture=False)
    finally:
        sdk.lib.dc_close(store)


def show_usage(stage, app, opener, driver, data, release_usage=None):
    exe = app / "Contents/MacOS/Dunlin Copilot"
    pid = int(subprocess.check_output(
        [opener, app, data, stage / "home", stage / "tmp"], text=True, timeout=20
    ))

    def owned():
        result = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], capture_output=True, text=True)
        return result.stdout.strip() == str(exe)

    def ax(*arguments):
        assert owned()
        return subprocess.check_output([driver, str(pid), *arguments], text=True, timeout=10).strip()

    def view(pattern):
        def find():
            closed_menu = ax("dump").split(" AXMenuBar ", 1)[0]
            return re.search(pattern, closed_menu, re.M)
        return wait(find, pattern)

    def press(target):
        assert ax("press", target) == "0", target

    try:
        wait(owned, "isolated native app")
        view(r"chat.row.owned-trajectory")
        press("chat.row.owned-trajectory")
        if release_usage is not None:
            view(r"chat.send")
            assert ax("set", "输入消息", PROMPT) == "0"
            press("chat.send")
            view(re.escape(ANSWER))
            press("trajectory.open")
            view(r"运行中")
            view(r"trajectory\.usage.*暂无 Token 用量")
            release_usage.set()
            db_path = (data / "trajectory.sqlite").as_uri() + "?mode=ro"

            def completed():
                with sqlite3.connect(db_path, uri=True) as db:
                    return db.execute("SELECT count(*) FROM segments WHERE status='completed'").fetchone()[0]

            wait(completed, "completed trajectory")
            with sqlite3.connect(db_path, uri=True) as db:
                raw, = db.execute("SELECT body FROM events WHERE kind='model.metrics'").fetchone()
                usage = json.loads(raw)
                assert (usage["input_tokens"], usage["output_tokens"], usage["total_tokens"]) == (1024, 25, 1049)
        else:
            press("trajectory.open")
        view(r"trajectory\.usage.*Token 用量 1[,，\u00a0\u202f ]?049 Token")
        view(r"输入 1[,，\u00a0\u202f ]?024.*输出 25")
        state = " as the active run settles" if release_usage is not None else " after cold launch"
        print("PASS native trajectory displays provider total, input and output" + state, flush=True)
    finally:
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "owned application exited")


def main():
    stage, app, opener, driver, sdk = [Path(arg).resolve() for arg in sys.argv[1:]]
    stage.mkdir(mode=0o700)
    data = stage / "data"
    for path in (stage / "home", stage / "tmp", data):
        path.mkdir(mode=0o700)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
        server.accepted = 0
        server.release_usage = threading.Event()
        seed(sdk, data, f"http://127.0.0.1:{server.server_port}/v1")
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            show_usage(stage, app, opener, driver, data, release_usage=server.release_usage)
            show_usage(stage, app, opener, driver, data)
            assert server.accepted == 1, server.accepted
            print("PASS provider receipt survived reopening with detail capture disabled and no replay")
        finally:
            server.release_usage.set()
            server.shutdown()


if __name__ == "__main__":
    main()
