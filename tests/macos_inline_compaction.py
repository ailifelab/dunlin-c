"""Observe native chat during a real context-recovery request to a loopback model."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import time

from desktop_context_summary_timeout import completion_stream
from desktop_provider_context_recovery_fallbacks import (
    CHECKPOINT, HISTORY_FACTS, HISTORY_PROMPT, OLD_TURNS as FALLBACK_HISTORY, OVERFLOW,
    SDK, SYSTEM, output, wire,
)


ANSWER = ", ".join(HISTORY_FACTS)
OLD_TURNS = [text[:700] for text in FALLBACK_HISTORY]


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
            data = self.rfile.read(int(self.headers["Content-Length"]))
            request = json.loads(data)
            messages = request["messages"]
            user = [row["content"] for row in messages if row["role"] == "user"]
            summary = str(messages[-1]["content"]).startswith(CHECKPOINT)
            status = 200
            if summary:
                assert not request.get("tools")
                assert len(data) < peer.overflow_size
                facts = [fact for fact in HISTORY_FACTS if any(fact in text for text in user)]
                assert facts
                phase, payload = "summary", output(dict(content=", ".join(facts)), 4)
                peer.summary_entered.set()
                assert peer.release.wait(15), "Native check did not release the paused summary"
            elif user == OLD_TURNS[:len(user)] and user:
                phase = "seed"
                payload = output(dict(content=f"Recorded direction {len(user)}."), len(user))
            elif user == [*OLD_TURNS, HISTORY_PROMPT]:
                peer.overflow_size = len(data)
                status, phase, payload = 400, "overflow", OVERFLOW
            else:
                assert user == [HISTORY_PROMPT] and len(data) < peer.overflow_size
                derived = " ".join(row["content"] for row in messages if row["role"] == "assistant")
                assert "Derived summary of earlier completed turns." in derived
                assert all(fact in derived for fact in HISTORY_FACTS)
                phase, payload = "final", output(dict(content=ANSWER), 6)
            peer.phases.append(phase)
            streamed = status == 200 and request["stream"]
            response = completion_stream(payload) if streamed else wire(payload)
        except Exception as error:
            peer.errors.append(repr(error))
            self.send_error(500)
            return
        try:
            self.send_response(status)
            self.send_header("Content-Type", "text/event-stream" if streamed else "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)
        except (BrokenPipeError, ConnectionResetError):
            assert summary


def seed(sdk, root, endpoint):
    data, home = root / "data", root / "home"
    data.mkdir(mode=0o700)
    home.mkdir(mode=0o700)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        listing = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        identity = Path(next(row["directory"] for row in listing["data"] if row["selected"]))
    finally:
        sdk.lib.dc_identity_close(catalog)
    profile = dict(id="owned-model", name="Owned context model", model="owned-context",
                   endpoint=endpoint, protocolName="chat", maxOutput=128, authentication="none",
                   enableThinking=False, systemPrompt=SYSTEM)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        registry = sdk.get(store, "config.save", revision=0, models=[profile], providers=[])
        config = wire(dict(base_url=endpoint, model=profile["model"], protocol="chat",
                           stream=False, desktop_auth="none", desktop_tools="noTools",
                           max_tokens=128, system_prompt=SYSTEM, enable_thinking=False))
        for chat in (b"owned-complete", b"owned-cancel"):
            assert sdk.lib.dc_add_chat(store, chat, chat, b"")
            plan = sdk.get(store, "chats.model.preview", chat=chat.decode(), target=profile["id"],
                           revision=registry["revision"])
            sdk.get(store, "chats.model.apply", chat=chat.decode(), target=plan["targetID"],
                    revision=plan["configRevision"], currentID=plan["currentID"], historyHash=plan["historyHash"],
                    pendingID=plan["pendingID"], currentImagePolicy=plan["currentImagePolicy"],
                    imagePolicy=plan["imagePolicy"])
            for message in OLD_TURNS:
                result = sdk.take(sdk.lib.dc_run(store, chat, config, message.encode(), None))
                assert result["status"] == "completed", result
    finally:
        sdk.lib.dc_close(store)
    (identity / "settings.json").write_text(
        json.dumps(dict(profileID=profile["id"], defaultProfileID=profile["id"], showReasoning=False)))
    return data, home


def exercise(root, peer, app, ax_tool, data, home):
    log = (root / "app.log").open("w")
    process = subprocess.Popen([app, "--data-dir", str(data)], stdout=log, stderr=log,
                               env=dict(os.environ, HOME=str(home), TMPDIR=str(root)))

    def ax(*args):
        return subprocess.check_output([ax_tool, str(process.pid), *args], text=True, timeout=6).strip()

    def expect(*present, absent=()):
        deadline = time.monotonic() + 12
        snapshot = ""
        while time.monotonic() < deadline:
            assert process.poll() is None
            snapshot = ax("dump").split(" AXMenuBar ", 1)[0]
            if all(marker in snapshot for marker in present) and not any(marker in snapshot for marker in absent):
                return snapshot
            time.sleep(0.12)
        print(snapshot[-12000:], flush=True)
        raise AssertionError((present, absent, peer.errors, peer.phases))

    try:
        time.sleep(0.6)
        for case in ("complete", "cancel"):
            peer.summary_entered.clear()
            peer.release.clear()
            row = "chat.row.owned-" + case
            expect(row)
            assert ax("press", row) == "0"
            expect(HISTORY_FACTS[0], "Owned context model", "chat.input", "chat.send")
            assert ax("set", "输入消息", HISTORY_PROMPT) == "0"
            expect(HISTORY_PROMPT)
            assert ax("press", "chat.send") == "0"
            assert peer.summary_entered.wait(10), (peer.errors, peer.phases)
            snapshot = expect("chat.context.compacting", "正在压缩上下文…", HISTORY_PROMPT,
                              "chat.input", "chat.stop", absent=("context.cancel", "正在整理上下文…"))
            assert snapshot.count("正在压缩上下文…") == 1
            print(f"{case}: progress, transcript and composer visible together", flush=True)
            if case == "complete":
                peer.release.set()
                expect(ANSWER, HISTORY_PROMPT, "chat.input", "chat.send",
                       absent=("chat.context.compacting", "chat.context.issue"))
                assert peer.phases[-1] == "final"
                print("complete: continued in place and progress cleared", flush=True)
            else:
                count = peer.phases.count("final")
                assert ax("press", "chat.stop") == "0"
                expect("chat.context.issue", "已取消上下文压缩", HISTORY_PROMPT,
                       "chat.input", "context.return", absent=("chat.context.compacting",))
                peer.release.set()
                assert ax("press", "context.return") == "0"
                expect(HISTORY_PROMPT, "chat.input", "chat.send", absent=("chat.context.issue",))
                assert peer.phases.count("final") == count
                print("cancel: stopped in place and dismissed the inline notice", flush=True)
        assert not peer.errors, peer.errors
    finally:
        peer.release.set()
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=8)
        log.close()


if __name__ == "__main__":
    app, sdk_path, ax_tool, directory = map(Path, sys.argv[1:])
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.phases, peer.errors = [], []
        peer.summary_entered, peer.release = threading.Event(), threading.Event()
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            root = directory.resolve()
            data, home = seed(SDK(sdk_path), root, f"http://127.0.0.1:{peer.server_port}/v1")
            exercise(root, peer, app, ax_tool, data, home)
        finally:
            peer.shutdown()
            worker.join()
