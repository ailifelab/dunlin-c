#!/usr/bin/env python3
"""Production Store: retain queued text across Stop, failure and cold open."""
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Thread
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire

stage, library, host = map(lambda name: Path(name).resolve(strict=True), sys.argv[1:])
assert (stage / "OWNER").read_text().startswith("Owner: macOS active chat followups")
sdk = SDK(str(library))
lib = sdk.lib
lib.dc_bind_identity.argtypes = [C.c_void_p, C.c_char_p]
lib.dc_bind_identity.restype = C.c_int


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        server = self.server
        try:
            data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert data["stream"] and not self.headers.get("Authorization"), data
            prompt = [row["content"] for row in data["messages"] if row["role"] == "user"][-1]
            server.requests.append(prompt)
            if prompt == "First turn.":
                release = "release"
                (server.root / "held").touch()
            else:
                assert prompt == "Queued text."
                assert "OWNED_UNSENT_ATTACHMENT" not in json.dumps(data)
                if server.mode == "failure":
                    system = "\n".join(row["content"] for row in data["messages"] if row["role"] == "system")
                    assert "前一轮已结算的工具结果" in system, data
                (server.root / "held-followup").touch()
                release = "release-followup" if server.mode in ("failure", "cross-chat") else None
            expires = time.monotonic() + 12
            while release and not (server.root / release).exists():
                assert time.monotonic() < expires
                time.sleep(.025)
            if prompt == "First turn." and server.mode != "cross-chat" and len(server.requests) == 1:
                self.send_error(401, "Owned synthetic terminal failure")
                return
            frame = dict(choices=[dict(index=0, delta=dict(content="Owned terminal reply."), finish_reason="stop")])
            body = b"data: " + wire(frame) + b"\n\ndata: [DONE]\n\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except BrokenPipeError:
            assert server.mode == "stop"
        except Exception as error:
            server.failures.append(repr(error))
            self.send_error(500)


def fixture(mode):
    with tempfile.TemporaryDirectory(dir=stage / "tmp", prefix="followup-hold.") as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
        server.root = Path(tmp)
        server.mode, server.requests, server.failures = mode, [], []
        data = server.root / "data"
        data.mkdir(mode=0o700)
        owner = lib.dc_open(os.fsencode(data))
        assert owner and lib.dc_bind_identity(owner, b"local")
        try:
            model = dict(id="fixture", name="Owned held chat", model="fixture", protocolName="chat",
                         endpoint=f"http://127.0.0.1:{server.server_port}/v1",
                         maxOutput=256, authentication="none")
            sdk.get(owner, "config.save", revision=0, providers=[], models=[model])
            assert lib.dc_add_chat(owner, b"running", b"Owned held chat", b"")
            sdk.get(owner, "chats.update", id="running", field="model", value="fixture")
            if mode == "cross-chat":
                assert lib.dc_add_chat(owner, b"other", b"Other chat", b"")
                sdk.get(owner, "chats.update", id="other", field="model", value="fixture")
                sdk.get(owner, "chats.update", id="other", field="draft", value="Earlier draft.")
        finally:
            lib.dc_close(owner)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            env = dict(os.environ, HOME=str(stage / "home"), CFFIXED_USER_HOME=str(stage / "home"),
                       TMPDIR=str(stage / "tmp"))
            subprocess.run([host, server.root, mode, "--data-dir", data], env=env, check=True, timeout=34)
            if mode == "stop":
                assert server.requests == ["First turn."], server.requests
                unsent = server.root / "unsent.txt"
                unsent.write_text("OWNED_UNSENT_ATTACHMENT")
                owner = lib.dc_open(os.fsencode(data))
                assert owner and lib.dc_bind_identity(owner, b"local")
                try:
                    sdk.get(owner, "attachments.queueFile", chat="running", path=str(unsent), format="text")
                finally:
                    lib.dc_close(owner)
                subprocess.run([host, server.root, "cold", "--data-dir", data], env=env, check=True, timeout=34)
            if mode == "cross-chat":
                with isolated_sqlite.connect(data / "conversations.sqlite") as sql:
                    assert sql.execute("SELECT draft FROM chat_properties WHERE chat='other'").fetchone() == (
                        "Other chat unsent draft.",)
            assert not server.failures and server.requests == ["First turn.", "Queued text."], (
                server.failures, server.requests)
        finally:
            server.shutdown()
            thread.join()


for scenario in ("stop", "failure", "cross-chat"):
    fixture(scenario)
