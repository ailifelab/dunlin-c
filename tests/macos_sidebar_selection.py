"""Check native sidebar navigation with an isolated identity and loopback model."""

import ctypes
import http.server
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time


sdk, app, ax_tool, scratch = sys.argv[1:]
library = ctypes.CDLL(sdk)
pointer, string = ctypes.c_void_p, ctypes.c_char_p
for name, arguments, result in (
    ("dc_identity_open", [string], pointer),
    ("dc_identity_request", [pointer, string], pointer),
    ("dc_identity_close", [pointer], None),
    ("dc_open", [string], pointer),
    ("dc_close", [pointer], None),
    ("dc_workspace_request", [pointer, string], pointer),
    ("dc_add_chat", [pointer, string, string, string], ctypes.c_int),
    ("dc_read_view", [string, string], pointer),
    ("dc_free", [pointer], None),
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
        self.server.prompts.append(request["messages"][-1]["content"])
        assert request["stream"], request
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.flush()
        assert self.server.release.wait(30)
        reply = {"choices": [{"index": 0, "delta": {"role": "assistant", "content": "OWNED_REPLY"},
                             "finish_reason": "stop"}]}
        self.wfile.write(b"data: " + json.dumps(reply).encode() + b"\n\ndata: [DONE]\n\n")


def seed(data, work, port):
    catalog = library.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        rows = response(library.dc_identity_request(catalog, b'{"op":"list"}'))
        identity = next(row["directory"] for row in rows if row["selected"])
    finally:
        library.dc_identity_close(catalog)
    store = library.dc_open(os.fsencode(identity))
    assert store
    try:
        def request(**fields):
            return response(library.dc_workspace_request(store, json.dumps(fields).encode()))

        model = dict(id="owned-model", name="Owned sidebar", model="fixture",
                     endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat",
                     maxOutput=256, authentication="none")
        request(op="config.save", revision=0, providers=[], models=[model])
        for chat, draft in (("owned-first", "OWNED_FIRST_DRAFT"), ("owned-second", "OWNED_SECOND_DRAFT")):
            assert library.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
            request(op="chats.update", id=chat, field="model", value=model["id"])
            request(op="chats.update", id=chat, field="draft", value=draft)
    finally:
        library.dc_close(store)
    return identity


def exercise(process, model, identity):
    def ax(*args):
        return subprocess.check_output([ax_tool, str(process.pid), *args], text=True, timeout=10)

    def expect(*markers):
        deadline = time.monotonic() + 10
        while True:
            try:
                snapshot = ax("dump")
            except subprocess.CalledProcessError:
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise
                time.sleep(0.12)
                continue
            if all(marker in snapshot for marker in markers):
                return
            assert time.monotonic() < deadline, snapshot
            time.sleep(0.12)

    first, second = "chat.row.owned-first", "chat.row.owned-second"
    expect(first, second)
    assert ax("press", first).strip() == "0"
    expect("chat.input", "OWNED_FIRST_DRAFT")
    print("PASS sidebar button opened the first chat with its persisted draft", flush=True)
    # 分段按钮现在带独立的辅助功能标识。按当前窗口的语言核对标签、选中状态和真实内容。
    packs = Path(__file__).resolve().parents[1] / "catalogs/languages"
    initial = ax("dump")
    def selected(identifier, title, flag):
        return f"AXRadioButton {identifier}  {title} {flag}"
    matches = []
    for code in ("en", "es", "zh-Hans", "zh-Hant"):
        labels = json.loads((packs / (code + ".json")).read_bytes())["messages"]
        if (selected("conversation.chat", labels["common.chat"], 1) in initial
                and selected("trajectory.open", labels["settings.activity"], 0) in initial
                and selected("conversation.calls", labels["media_views.phone_records_58a32667a"], 0) in initial):
            matches.append((code, labels))
    assert len(matches) == 1, [line for line in initial.splitlines() if "AXRadioButton" in line]
    language, labels = matches[0]
    for identifier, title, pane in (
            ("trajectory.open", labels["settings.activity"], "trajectory.refresh"),
            ("conversation.calls", labels["media_views.phone_records_58a32667a"],
             labels["media_views.there_record_8faf4e073"])):
        assert ax("press", identifier).strip() == "0"
        expect(selected(identifier, title, 1), pane)
    print("PASS selected tabs and localized titles", language, flush=True)
    print("PASS conversation picker opened the trajectory and call history panes", flush=True)
    assert ax("select", second).strip() == "0"
    expect("chat.input", "OWNED_SECOND_DRAFT")
    assert ax("select", second).strip() == "0"
    expect("chat.input", "OWNED_SECOND_DRAFT")
    print("PASS native List selection and repeated selection kept the second draft", flush=True)
    assert ax("press", "chat.send").strip() == "0"
    expect("chat.stop")
    assert ax("select", first).strip() == "0"
    expect("chat.input", "chat.send", "OWNED_FIRST_DRAFT")
    model.release.set()
    expect("chat.input", "OWNED_FIRST_DRAFT")
    assert model.prompts == ["OWNED_SECOND_DRAFT"], model.prompts
    print("PASS switching from a running chat opened the ordinary composer without auto-sending the draft", flush=True)
    # 滚动容器和文本框共用 chat.input，只能修改实际的文本框。
    editor, = re.findall(r"(?m)^(\d+) AXTextArea chat\.input ", ax("dump"))
    assert ax("set", "#" + editor, "OWNED_EDITED_DRAFT").strip() == "0"
    expect("chat.input", "OWNED_EDITED_DRAFT")
    deadline = time.monotonic() + 5
    while True:
        metadata = response(library.dc_read_view(os.fsencode(identity),
                            b'{"op":"chats.metadata","id":"owned-first"}'))
        if metadata["draft"] == "OWNED_EDITED_DRAFT":
            break
        assert time.monotonic() < deadline, metadata
        time.sleep(0.12)
    print("PASS editing the composer persisted the draft to the selected chat", flush=True)


with tempfile.TemporaryDirectory(prefix="owned-sidebar-", dir=scratch) as folder, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as model:
    root = Path(folder)
    home, data, work = (root / name for name in ("home", "data", "work"))
    for directory in home, data, work:
        directory.mkdir(mode=0o700)
    identity = seed(data, work, model.server_port)
    model.release, model.prompts = threading.Event(), []
    threading.Thread(target=model.serve_forever, daemon=True).start()
    app_output = Path(scratch) / "native-app.log"
    with app_output.open("wb") as output:
        process = subprocess.Popen([app, "--data-dir", str(data)], stdout=output, stderr=output,
                                   env=dict(os.environ, HOME=str(home), TMPDIR=folder))
        try:
            time.sleep(0.5)
            exercise(process, model, identity)
        finally:
            model.release.set()
            process.terminate()
            process.wait(timeout=8)
    warning = "Publishing changes from within view updates is not allowed"
    unified_log = subprocess.check_output(
        ["/usr/bin/log", "show", "--last", "3m", "--info", "--debug", "--style", "compact",
         "--predicate", f'processIdentifier == {process.pid} AND eventMessage CONTAINS "Publishing changes"'],
        text=True, timeout=25)
    (Path(scratch) / "native-unified.log").write_text(unified_log)
    assert warning not in unified_log and warning not in app_output.read_text()
    print("PASS no SwiftUI publishing warning in the isolated app output or unified log")
