"""Test separate native foreground turns and approval waits against a loopback model."""

import ctypes
import http.server
import json
import os
from pathlib import Path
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

        model = dict(id="owned-model", name="Owned parallel chats", model="fixture",
                     endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat",
                     maxOutput=256, authentication="none")
        request(op="config.save", revision=0, providers=[], models=[model])
        for chat, draft in (("owned-first", "OWNED_FIRST_DRAFT"), ("owned-second", "OWNED_SECOND_DRAFT")):
            workspace = work / chat
            workspace.mkdir(mode=0o700)
            assert library.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(workspace))
            request(op="chats.update", id=chat, field="model", value=model["id"])
            request(op="chats.update", id=chat, field="draft", value=draft)
    finally:
        library.dc_close(store)
    settings = Path(identity) / "settings.json"
    settings.write_text(json.dumps(dict(profileID="owned-model", defaultProfileID="owned-model",
                                        theme="system", showReasoning=False)))
    settings.chmod(0o600)
    return identity


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        incoming = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        try:
            assert incoming["stream"]
            messages = incoming["messages"]
            content = messages[-1].get("content")
            marker = next((entry.get("content") for entry in reversed(messages)
                           if entry["role"] == "user"), None)
            self.server.prompts.append((marker, content))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            if content in ("hold first stream", "hold new stream"):
                self.event(dict(role="assistant", content={
                    "hold first stream": "FIRST_PARTIAL",
                    "hold new stream": "NEW_CHAT_PARTIAL",
                }[content]))
                assert self.server.release.wait(45)
                self.event({"content": " NEW_CHAT_COMPLETE" if content == "hold new stream" else " FIRST_UNEXPECTED"}, "stop")
            elif content in ("review first file", "review second file"):
                path = "first-forbidden.txt" if content == "review first file" else "second-forbidden.txt"
                arguments = dict(path=path, text="denied fixture write", expected_sha256="new")
                self.event(dict(role="assistant", tool_calls=[
                    dict(index=0, id="same-provider-id", type="function",
                         function=dict(name="write_file", arguments=json.dumps(arguments)))
                ]), "tool_calls")
            elif marker == "review second file" and messages[-1]["role"] == "tool":
                self.event(dict(role="assistant", content="SECOND_REVIEW_SETTLED"), "stop")
            elif content == "first after stop":
                assert not any(entry.get("content") == "hold first stream" for entry in messages)
                assert not any("NEW_CHAT" in str(entry.get("content")) for entry in messages)
                self.event(dict(role="assistant", content="FIRST_NEW_TURN_COMPLETE"), "stop")
            else:
                raise AssertionError(f"unexpected request {messages[-1]}")
            self.wfile.write(b"data: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as error:
            self.server.errors.append(repr(error))

    def event(self, delta, finish=None):
        row = dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])
        self.wfile.write(b"data: " + json.dumps(row).encode() + b"\n\n")
        self.wfile.flush()


def exercise(process, model, identity, work):
    def ax(*args):
        return subprocess.check_output([ax_tool, str(process.pid), *args], text=True, timeout=8).strip()

    def expect(*present, absent=(), stage):
        deadline = time.monotonic() + 12
        while True:
            snapshot = "\n".join(line for line in ax("dump").splitlines()
                                 if " AXMenu" not in line or " AXMenuButton " in line)
            if all(marker in snapshot for marker in present) and all(marker not in snapshot for marker in absent):
                return
            assert time.monotonic() < deadline, f"{stage}\n{snapshot}"
            time.sleep(0.12)

    def press(element):
        assert ax("press", element) == "0"

    def send(prompt):
        expect("chat.input", "chat.send", absent=("chat.stop",), stage=f"ready for {prompt}")
        assert ax("set", "输入消息", prompt) == "0"
        expect(prompt, stage=f"entered {prompt}")
        press("chat.send")

    def rows(chat):
        request = json.dumps(dict(op="chat.messages", chat=chat)).encode()
        return response(library.dc_read_view(os.fsencode(identity), request))

    first = "chat.row.owned-first"
    second = "chat.row.owned-second"
    expect(first, second, stage="two seeded sidebar rows")
    press(first)
    send("hold first stream")
    expect("FIRST_PARTIAL", "chat.stop", stage="first stream entered")
    press(second)
    expect("chat.input", "chat.send", "OWNED_SECOND_DRAFT", absent=("FIRST_PARTIAL", "chat.stop"),
           stage="second chat opens its normal composer while first is held")
    assert model.prompts == [("hold first stream", "hold first stream")]
    press("chat.new")
    expect("chat.input", "chat.send", absent=("OWNED_SECOND_DRAFT", "chat.stop"),
           stage="create new chat while the first chat is held")
    send("hold new stream")
    expect("NEW_CHAT_PARTIAL", "chat.stop", absent=("FIRST_PARTIAL",), stage="second model request overlapped")
    assert [key for key, _ in model.prompts] == ["hold first stream", "hold new stream"]
    snapshot = ax("dump")
    new = next(token for token in snapshot.split() if token.startswith("chat.row.")
               and token not in {first, second})
    press(first)
    expect("FIRST_PARTIAL", "chat.stop", absent=("NEW_CHAT_PARTIAL",), stage="return to first stream")
    press("chat.stop")
    expect("chat.send", "本次请求已停止", absent=("FIRST_PARTIAL", "NEW_CHAT_PARTIAL", "chat.stop"),
           stage="first chat settled its own Stop")
    press(new)
    expect("NEW_CHAT_PARTIAL", "chat.stop", absent=("本次请求已停止",), stage="peer stream survived Stop")
    model.release.set()
    expect("NEW_CHAT_COMPLETE", "chat.send", absent=("chat.stop",), stage="peer committed its reply")
    press(first)
    expect("本次请求已停止", absent=("NEW_CHAT_COMPLETE",), stage="first cancellation result belongs to first chat")
    send("first after stop")
    expect("FIRST_NEW_TURN_COMPLETE", "chat.send", absent=("chat.stop",), stage="first chat sends again")
    assert "FIRST_NEW_TURN_COMPLETE" in json.dumps(rows("owned-first"))
    assert "NEW_CHAT_COMPLETE" not in json.dumps(rows("owned-first"))
    assert "NEW_CHAT_COMPLETE" in json.dumps(rows(new.removeprefix("chat.row.")))
    assert "FIRST_UNEXPECTED" not in json.dumps(rows("owned-first"))
    print("PASS distinct foreground model requests overlapped, Stop and history stayed with their chat", flush=True)

    send("review first file")
    first_panel = "chat.approval.owned-first"
    second_panel = "chat.approval.owned-second"
    expect(first_panel, "first-forbidden.txt", stage="first chat awaits approval")
    press(second)
    send("review second file")
    expect(first_panel, second_panel, "second-forbidden.txt", stage="two independent pending approvals")
    press(first)
    press("chat.stop")
    expect(second_panel, "second-forbidden.txt", absent=(first_panel,),
           stage="Stop canceled the first approval while leaving the second pending")
    press(second)
    press("approval.deny")
    expect("chat.send", absent=(first_panel, second_panel, "chat.stop"), stage="second approval was independently denied")
    assert not (work / "owned-first" / "first-forbidden.txt").exists()
    assert not (work / "owned-second" / "second-forbidden.txt").exists()
    assert model.errors == [], model.errors
    print("PASS Stop dismissed only its own approval and the peer could be denied independently", flush=True)


with tempfile.TemporaryDirectory(prefix="owned-chat-concurrency-", dir=scratch) as folder, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as model:
    root = Path(folder)
    home, data, work = (root / name for name in ("home", "data", "work"))
    for directory in home, data, work:
        directory.mkdir(mode=0o700)
    identity = seed(data, work, model.server_port)
    model.release, model.prompts, model.errors = threading.Event(), [], []
    threading.Thread(target=model.serve_forever, daemon=True).start()
    app_output = Path(scratch) / "macos-foreground-concurrency-app.log"
    with app_output.open("wb") as output:
        process = subprocess.Popen([app, "--data-dir", str(data)], stdout=output, stderr=output,
                                   env=dict(os.environ, HOME=str(home), TMPDIR=folder))
        try:
            time.sleep(0.5)
            exercise(process, model, identity, work)
        finally:
            model.release.set()
            process.terminate()
            process.wait(timeout=8)
