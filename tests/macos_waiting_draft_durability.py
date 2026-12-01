"""Verify the waiting chat's edit survives an interrupted native model turn."""

import ctypes
import http.server
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import threading
import time

from desktop_skill_draft_management import SDK
from macos_trajectory_usage import wait


RUNNING = "owned-running"
WAITING = "owned-waiting"
INITIAL = "Initial waiting draft"
EDITED = "Edited waiting draft 世界"
QUIT_EDIT = "Final edit before ordinary Quit 世界"
PROMPT = "Keep this separate owned reply running"
PARTIAL = "Uncommitted owned model fragment"


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        if (
            self.path != "/v1/chat/completions" or request.get("model") != "owned-draft-fixture"
            or not request.get("stream") or request["messages"][-1]["content"] != PROMPT
        ):
            self.send_error(400)
            return
        response = dict(choices=[dict(index=0, delta={"role": "assistant", "content": PARTIAL}, finish_reason=None)])
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(b"data: " + json.dumps(response).encode() + b"\n\n")
        self.wfile.flush()
        self.server.holding.set()
        self.server.release.wait(45)


def seed(sdk, data, port):
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        reply = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert reply["ok"], reply
        selected = next(row for row in reply["data"] if row["selected"])
        identity = Path(selected["directory"]).resolve(strict=True)
        identity.relative_to(data)
    finally:
        sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        sdk.get(store, "config.save", revision=0, providers=[], models=[dict(
            id="owned-fixture", name="Owned fixture", model="owned-draft-fixture",
            endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat",
            maxOutput=128, authentication="none",
        )])
        for chat, draft in ((RUNNING, PROMPT), (WAITING, INITIAL)):
            assert sdk.lib.dc_add_chat(store, chat.encode(), chat.encode(), b"")
            sdk.get(store, "chats.update", id=chat, field="model", value="owned-fixture")
            sdk.get(store, "chats.update", id=chat, field="draft", value=draft)
    finally:
        sdk.lib.dc_close(store)
    return identity


def exercise(stage, app, opener, driver, sdk, data, identity, server):
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk.lib.dc_read_view.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    sdk.lib.dc_read_view.restype = ctypes.c_void_p
    pid = None

    def read(op, **fields):
        request = json.dumps(dict(op=op, **fields)).encode()
        reply = sdk.take(sdk.lib.dc_read_view(os.fsencode(identity), request))
        assert reply["ok"], reply
        return reply["data"]

    def owned():
        if pid is None:
            return False
        process = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], capture_output=True, text=True)
        return process.stdout.strip() == str(executable)

    def launch():
        nonlocal pid
        assert not owned()
        pid = int(subprocess.check_output(
            [opener, app, data, stage / "home", stage / "tmp"], text=True, timeout=20
        ))
        wait(owned, "owned native process")

    def ax(*arguments):
        assert owned()
        return subprocess.check_output([driver, str(pid), *arguments], text=True, timeout=10).strip()

    def dump():
        return ax("dump").split(" AXMenuBar ", 1)[0]

    def matching(*markers):
        snapshot = dump()
        return snapshot if all(marker in snapshot for marker in markers) else None

    def expect(*markers):
        return wait(lambda: matching(*markers), ", ".join(markers))

    def press(target):
        assert ax("press", target) == "0", target

    def draft():
        return read("chats.metadata", id=WAITING)["draft"]

    def capture(name, snapshot):
        (stage / f"{name}.ax").write_text(snapshot + "\n")

    def graceful_quit():
        # Use the application's native Quit menu action. A signal would not
        # exercise applicationShouldTerminate or the draft-queue drain.
        menu = ax("dump")
        quit_item = next(
            (match.group(1) for row in menu.splitlines()
             if (match := re.match(r"^(\d+) AXMenuItem .*?(?:Quit|退出)\s*Dunlin Copilot(?:\s|$)", row))),
            None,
        )
        assert quit_item is not None, "owned app Quit menu item not found"
        capture("idle-before-graceful-edit", expect("chat.input", EDITED))
        assert ax("set", "输入消息", QUIT_EDIT) == "0"
        before_quit = draft()
        press(f"#{quit_item}")
        wait(lambda: not owned(), "owned application quit after a final editor change")
        after_quit = draft()
        launch()
        expect(f"chat.row.{WAITING}")
        press(f"chat.row.{WAITING}")
        capture("graceful-reopen", expect("chat.input", QUIT_EDIT))
        return before_quit, after_quit, draft()

    try:
        assert draft() == INITIAL
        launch()
        expect(f"chat.row.{RUNNING}", f"chat.row.{WAITING}")
        press(f"chat.row.{RUNNING}")
        expect("chat.input", PROMPT)
        press("chat.send")
        assert server.holding.wait(10), "loopback did not hold an admitted stream"
        expect("chat.stop", PARTIAL)
        press(f"chat.row.{WAITING}")
        expect("chat.input", "chat.send", INITIAL)
        assert ax("set", "输入消息", EDITED) == "0"
        capture("visible-edit", expect("chat.input", EDITED))

        # Observe the canonical draft through a separate read-only connection.
        # Never release the model response before the persistence observation.
        deadline = time.monotonic() + 4
        held = draft()
        while held != EDITED and time.monotonic() < deadline:
            time.sleep(0.1)
            held = draft()
        assert not server.release.is_set() and len(server.requests) == 1
        assert owned()
        print(f"canonical draft while model response is held: {held!r}", flush=True)
        capture("before-abrupt-exit", expect("chat.input", EDITED))
        assert read("chat.messages", chat=WAITING) == []
        initial_pid = pid
        os.kill(pid, signal.SIGKILL)
        wait(lambda: not owned(), "abruptly ended owned native process")
        after_kill = draft()

        launch()
        assert pid != initial_pid
        expect(f"chat.row.{WAITING}", f"chat.row.{RUNNING}")
        press(f"chat.row.{WAITING}")
        reopened = expect("chat.input", after_kill)
        capture("cold-reopen", reopened)
        time.sleep(1.5)
        assert len(server.requests) == 1, "cold launch replayed or sent the waiting chat"
        assert read("chat.messages", chat=WAITING) == []
        cold = draft()
        observations = dict(
            before_stream_release=held, after_abrupt_exit=after_kill, after_cold_open=cold,
            model_requests=len(server.requests), response_gate_released=server.release.is_set(),
            owned_pids=[initial_pid, pid],
        )
        (stage / "observations.json").write_text(json.dumps(observations, ensure_ascii=False, indent=2) + "\n")
        print(f"canonical draft after abrupt exit: {after_kill!r}; after cold open: {cold!r}", flush=True)
        assert held == after_kill == cold == EDITED, "waiting draft was not durable independently of the running turn"
        print("PASS waiting edit persisted during held SSE and survived owned process loss without replay", flush=True)
        before_quit, after_quit, graceful_cold = graceful_quit()
        observations.update(
            canonical_before_graceful_quit=before_quit, canonical_after_graceful_quit=after_quit,
            after_graceful_cold_open=graceful_cold, final_model_requests=len(server.requests),
        )
        (stage / "observations.json").write_text(json.dumps(observations, ensure_ascii=False, indent=2) + "\n")
        assert after_quit == graceful_cold == QUIT_EDIT, "ordinary Quit lost the final idle edit"
        assert len(server.requests) == 1 and read("chat.messages", chat=WAITING) == []
        print("PASS final idle edit survived native Quit and a second cold open without replay", flush=True)
    except BaseException:
        if owned():
            capture("failed", dump())
        raise
    finally:
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "owned native process stopped")


def main():
    stage, app, opener, driver, sdk_path = [Path(arg).resolve() for arg in sys.argv[1:]]
    stage.mkdir(mode=0o700)
    data = stage / "data"
    for directory in (data, stage / "home", stage / "tmp"):
        directory.mkdir(mode=0o700)
    sdk = SDK(sdk_path)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
        server.requests = []
        server.holding, server.release = threading.Event(), threading.Event()
        identity = seed(sdk, data, server.server_port)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            exercise(stage, app, opener, driver, sdk, data, identity, server)
        finally:
            server.release.set()
            server.shutdown()


if __name__ == "__main__":
    main()
