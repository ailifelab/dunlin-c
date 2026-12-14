"""Owned macOS application and two disposable Keychain accounts."""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import time
from uuid import uuid4

from desktop_skill_draft_management import SDK, wire


OLD = "owned-fixture-old-bearer"
NEW = "owned-fixture-rotated-bearer"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.server.observed.append(self.headers.get("Authorization", ""))
        request = len(self.server.observed)
        first_request = request == 1
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def event(content, finish=None):
            row = dict(choices=[dict(index=0, delta=dict(role="assistant", content=content), finish_reason=finish)])
            self.wfile.write(b"data: " + wire(row) + b"\n\n")
            self.wfile.flush()

        try:
            event("OWNED_CREDENTIAL_REQUEST_ENTERED")
            if first_request:
                if self.server.after_save.wait(75):
                    event(" OWNED_ORIGINAL_STREAM_CONTINUED")
                self.server.release.wait(15)
            else:
                event("OWNED_CREDENTIAL_REQUEST_COMPLETE", "stop")
                self.wfile.write(b"data: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):
            pass


def seed(app, base, endpoint, reference):
    sdk = SDK(app.with_name("Dunlin Copilot.debug.dylib"))
    identities = sdk.lib.dc_identity_open(os.fsencode(base / "data"))
    assert identities
    try:
        rows = sdk.take(sdk.lib.dc_identity_request(identities, b'{"op":"list"}'))["data"]
        state, = (Path(row["directory"]).resolve() for row in rows if row["selected"])
    finally:
        sdk.lib.dc_identity_close(identities)
    assert state.is_relative_to(base / "data")
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    try:
        model = dict(id="owned-model", model="fixture", name="Owned bearer model", endpoint=endpoint,
                     protocolName="chat", authentication="bearer", maxOutput=1024,
                     credentialID=reference, credentialRevision=1)
        sdk.get(store, "config.save", revision=0, models=[model], providers=[])
        assert sdk.lib.dc_add_chat(store, b"owned-chat", b"Owned credential chat", b"")
        sdk.get(store, "chats.update", id="owned-chat", field="model", value=model["id"])
    finally:
        sdk.lib.dc_close(store)
    return state / "conversations.sqlite"


@contextmanager
def opened(app, ax, base, label):
    env = dict(HOME=str(base / "home"), CFFIXED_USER_HOME=str(base / "home"), TMPDIR=str(base / "tmp"),
               PATH="/usr/bin:/bin:/usr/sbin:/sbin", NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    for key in ("HTTP_PROXY","HTTPS_PROXY","ALL_PROXY"):
        env[key] = env[key.lower()] = "http://127.0.0.1:1"
    with (base / (label + ".log")).open("w") as log, subprocess.Popen(
        [app, "--data-dir", base / "data"], env=env, stdout=log, stderr=log
    ) as process:
        def drive(*args):
            return subprocess.check_output([ax, str(process.pid), *args], timeout=7, text=True).strip()

        def dump():
            return drive("dump")

        def wait(predicate, name):
            until = time.monotonic() + 16
            while time.monotonic() < until:
                if predicate():
                    return
                time.sleep(.15)
            keys = ("provider.", "chat.", "密钥", "回合", "已保存", "未应用", "凭据", "OWNED_")
            print("\n".join(line for line in dump().splitlines() if any(key in line for key in keys)
                            and " AXMenu" not in line), flush=True)
            raise AssertionError(name)

        def show(*labels):
            def visible():
                tree = dump()
                return all(label in tree for label in labels)
            wait(visible, labels)

        def press(label):
            show(label)
            assert drive("press", label) == "0", label

        def send(prompt):
            show("chat.send")
            assert drive("set", "输入消息", prompt) == "0"
            show(prompt)
            press("chat.send")

        try:
            until = time.monotonic() + 15
            while time.monotonic() < until:
                assert process.poll() is None
                result = subprocess.run(["/usr/bin/lsappinfo", "info", "-only", "bundleID",
                                         "-app", str(process.pid)], text=True, capture_output=True)
                if "org.dunlin.desktop" in result.stdout:
                    break
                time.sleep(.12)
            show("chat.row.owned-chat")
            yield process, drive, wait, show, press, send
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=7)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


def main():
    bundle, ax, vault, scratch = (Path(arg).resolve() for arg in sys.argv[1:5])
    group = sys.argv[5]
    assert bundle.parent.name == "native" and bundle.is_relative_to(scratch.parent)
    assert scratch.is_dir() and scratch.parent.name.startswith("macos-standalone-credential-ui-")
    app = bundle / "Contents/MacOS/Dunlin Copilot"
    with TemporaryDirectory(prefix="native-rotation-", dir=scratch) as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        base = Path(tmp)
        for entry in ("home", "tmp", "data"):
            (base / entry).mkdir(mode=0o700)
        reference = str(uuid4()).upper()
        database = seed(app, base, f"http://127.0.0.1:{peer.server_port}/v1", reference)
        peer.after_save, peer.release, peer.observed = Event(), Event(), []
        thread = Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        owned = {reference}

        def saved():
            with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
                models, = db.execute("SELECT models FROM configuration_registry").fetchone()
            configuration, = json.loads(models)
            return configuration

        try:
            subprocess.run([vault, "add", group, reference, OLD], check=True)
            with opened(app, ax, base, "cold") as (process, drive, wait, show, press, send):
                press("chat.row.owned-chat")
                send("Hold a credential rotation turn")
                show("OWNED_CREDENTIAL_REQUEST_ENTERED", "chat.stop")
                assert peer.observed == ["Bearer " + OLD]
                press("settings.open")
                press("模型")
                press("model.list.edit.owned-model")
                show("model.key", "model.save")
                assert drive("set-secure", "model.key", NEW) == "secure AXSet status 0"
                press("model.save")
                wait(lambda: saved()["credentialRevision"] == 2, "rotated credential committed")
                replacement = saved()["credentialID"]
                assert replacement != reference
                owned.add(replacement)
                show("已保存")
                peer.after_save.set()
                show("OWNED_ORIGINAL_STREAM_CONTINUED", "chat.stop")
                assert peer.observed == ["Bearer " + OLD]
                print("PASS native standalone secure field and Save persisted version 2 while the old stream continued",
                      flush=True)
                process.kill()
                process.wait(timeout=5)
            peer.release.set()
            with opened(app, ax, base, "resume") as (_, _, wait, show, press, _):
                press("chat.row.owned-chat")
                subprocess.run([vault, "delete", group, reference], check=True)
                press("chat.outcome.resume")
                show("原回合的 API 密钥已不可用")
                assert peer.observed == ["Bearer " + OLD]
                subprocess.run([vault, "add", group, reference, OLD], check=True)
                print("PASS a missing original Keychain entry cannot fall back to the replacement", flush=True)
                press("chat.outcome.resume")
                show("OWNED_CREDENTIAL_REQUEST_COMPLETE")
                wait(lambda: len(peer.observed) == 2, "same admitted turn after restart")
                def original_completed():
                    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
                        return db.execute("SELECT count(*) FROM run_records WHERE status='completed'").fetchone() == (1,)
                wait(original_completed, "the recovered turn settled")
                assert peer.observed == ["Bearer " + OLD, "Bearer " + OLD]
                print("PASS cold resume used the original Keychain version", flush=True)
            with opened(app, ax, base, "next-turn") as (_, _, wait, show, press, send):
                press("chat.row.owned-chat")
                send("Send a new turn with the rotated key")
                wait(lambda: len(peer.observed) == 3, "fresh turn")
                assert peer.observed == ["Bearer " + OLD, "Bearer " + OLD, "Bearer " + NEW]
            print("PASS native restart recovered with the prior Keychain entry and fresh turn used the replacement", flush=True)
        finally:
            if saved()["credentialRevision"] == 2:
                owned.add(saved()["credentialID"])
            for key in owned:
                subprocess.run([vault, "delete", group, key], check=True)
            peer.after_save.set()
            peer.release.set()
            peer.shutdown()
            thread.join()
            print("PASS exact owned test Keychain entries removed", flush=True)


if __name__ == "__main__":
    main()
