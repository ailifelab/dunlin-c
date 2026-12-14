"""Signed macOS settings and a held turn against an owned loopback model."""
from contextlib import closing
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
import time

from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append((self.path, request))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def event(content, finish=None):
            reply = dict(choices=[dict(index=0, delta=dict(role="assistant", content=content), finish_reason=finish)])
            self.wfile.write(b"data: " + wire(reply) + b"\n\n")
            self.wfile.flush()

        event("OWNED_STREAM_STARTED")
        assert self.server.release.wait(90)
        event("OWNED_STREAM_COMPLETE", "stop")
        self.wfile.write(b"data: [DONE]\n\n")


def seed(sdk, root, endpoint):
    identities = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert identities
    try:
        rows = sdk.take(sdk.lib.dc_identity_request(identities, b'{"op":"list"}'))["data"]
        state, = (Path(row["directory"]).resolve() for row in rows if row["selected"])
    finally:
        sdk.lib.dc_identity_close(identities)
    assert state.is_relative_to(root / "data")
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    try:
        providers = [dict(id=key, name="Owned " + key, endpoint=endpoint, protocolName="chat", authentication="none")
                     for key in ["active-provider", "idle-provider"]]
        models = [dict(id=key, name="Owned " + key, endpoint=endpoint, protocolName="chat",
                       model=key, authentication="none", providerID=provider, maxOutput=1024)
                  for key, provider in [("active-model", "active-provider"), ("idle-model", "idle-provider")]]
        sdk.get(store, "config.save", revision=0, models=models, providers=providers)
        assert sdk.lib.dc_add_chat(store, b"owned-chat", b"Owned fixture chat", os.fsencode(root / "work"))
        sdk.get(store, "chats.update", id="owned-chat", field="model", value="active-model")
    finally:
        sdk.lib.dc_close(store)
    return state / "conversations.sqlite"


def exercise(ax, database, peer):
    def wait_for(test, label):
        until = time.monotonic() + 12
        while time.monotonic() < until:
            if test():
                return
            time.sleep(.15)
        relevant = ("model.", "provider.", "关联模型", "未应用", "配置", "钥匙串", "身份", "放弃", "Owned")
        observed = "\n".join(line for line in ax("dump").splitlines()
                             if not " AXMenu" in line and any(key in line for key in relevant))
        raise AssertionError((label, observed))

    def show(*labels):
        wait_for(lambda: all(label in ax("dump") for label in labels), labels)

    def press(label):
        show(label)
        assert ax("press", label) == "0", label

    def set_text(label, text, action="type"):
        show(label)

        def entered():
            return any(label in line and text in line.replace(",", "") for line in ax("dump").splitlines())

        if action == "type":
            try:
                ax("replace-text", label, text)
                if entered():
                    return
            except subprocess.CalledProcessError:
                pass
            for _ in range(3):
                assert ax("type", label, text) == ""
                time.sleep(.35)
                if entered():
                    return
        else:
            assert ax("set", label, text) == "0"
        wait_for(entered, label)

    def registry_rows(field):
        with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
            row = db.execute("SELECT models,providers FROM configuration_registry").fetchone()
        return json.loads(row[field])

    def registry(field, key):
        return next((value for value in registry_rows(field) if value["id"] == key), None)

    def blocked(label):
        show(label)
        try:
            ax("press", label)
        except subprocess.CalledProcessError:
            return
        assert "已有聊天保留" not in ax("dump"), label

    def remove(label):
        show(label)
        try:
            ax("press", label)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            pass  # AXPress can wait for the modal button even after the alert has opened.
        show("已有聊天保留")
        press("删除")

    def send(prompt):
        show("chat.send")
        set_text("输入消息", prompt, "set")
        show(prompt)
        press("chat.send")

    press("chat.row.owned-chat")
    send("Hold this owned settings turn")
    show("OWNED_STREAM_STARTED", "chat.stop")
    assert peer.requests[0][1]["max_tokens"] == 1024
    press("settings.open")
    press("服务商")
    assert "回合运行中。可在聊天工具栏选择下一轮模型。" not in ax("dump"), "settings replaced by read-only inventory"
    blocked("provider.delete.active-provider")
    press("provider.edit.active-provider")
    set_text("provider.name", "Owned active provider edited")
    updated_endpoint = f"http://127.0.0.1:{peer.server_port}/updated"
    set_text("provider.endpoint", updated_endpoint)
    press("provider.save")
    wait_for(lambda: registry(1, "active-provider")["name"] == "Owned active provider edited", "provider save during turn")
    assert registry(0, "active-model")["endpoint"] == updated_endpoint
    press("服务商")
    press("provider.add")
    set_text("provider.name", "Owned added provider")
    press("provider.save")
    press("服务商")
    show("Owned added provider")
    press("模型")
    blocked("model.list.delete.active-model")
    press("model.list.edit.active-model")
    press("到能力与预算修改输出上限")
    set_text("model.outputBudget", "2048")
    press("model.save")
    wait_for(lambda: registry(0, "active-model")["maxOutput"] == 2048, "bounded model edit during turn")
    press("模型")
    remove("model.list.delete.idle-model")
    wait_for(lambda: registry(0, "idle-model") is None, "unused model removed")
    press("configuration.manual-model")
    set_text("model.id", "owned-added-model")
    press("model.save")
    wait_for(lambda: any(model["model"] == "owned-added-model" for model in registry_rows(0)), "model added")
    press("服务商")
    remove("provider.delete.idle-provider")
    wait_for(lambda: registry(1, "idle-provider") is None, "unused provider removed")
    assert len(peer.requests) == 1
    print("PASS native provider and model management completed while the request was held", flush=True)
    peer.release.set()
    wait_for(lambda: "chat.stop" not in ax("dump"), "held request finished")
    ax("close", "设置")
    send("Check the next configuration")
    wait_for(lambda: len(peer.requests) == 2, "second model request")
    assert [(path, request["max_tokens"]) for path, request in peer.requests] == [
        ("/v1/chat/completions", 1024), ("/updated/chat/completions", 2048)]
    print("PASS the held request kept its original route and budget, and the next used the saved settings", flush=True)


def main():
    bundle, ax, evidence = (Path(arg).resolve() for arg in sys.argv[1:])
    assert any(part.startswith("live-model-settings.") for part in bundle.parts)
    app = bundle / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(app.with_name("Dunlin Copilot.debug.dylib"))
    evidence.mkdir()
    with TemporaryDirectory(prefix="owned-live-settings-", dir=evidence.parent) as scratch, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        root = Path(scratch)
        for name in ("home", "tmp", "data", "work"):
            (root / name).mkdir(mode=0o700)
        peer.release = Event()
        peer.requests = []
        thread = Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            database = seed(sdk, root, f"http://127.0.0.1:{peer.server_port}/v1")
            with open_app(app, ax, root, evidence) as driver:
                try:
                    exercise(driver, database, peer)
                finally:
                    peer.release.set()
        finally:
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
