#!/usr/bin/env python3
"""Exercise inline continuation of a real interrupted batch in macOS Copilot.

Usage: python3 -B tests/macos_native_saved_batch_resume.py APP AX_DRIVER
       [--baseline] [--stage OWNED_DIRECTORY]

APP must be a staged standard Xcode Debug bundle with its debug dylib.
AX_DRIVER uses the PID/command interface of tests/macos_accessibility.swift.
Run serially in an Accessibility-enabled macOS login session.
"""
import argparse
from contextlib import closing, contextmanager
import ctypes as C
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Lock, Thread
import time
import traceback

from desktop_interrupted_correction import Approval, Cancel, Event as HookEvent, Hooks, call
from desktop_skill_draft_management import SDK, wire
from macos_native_chat_steer import APPROVAL_MARKERS, chunk


CHAT = "owned-saved-batch"
MODEL = "owned-saved-batch-model"
PROMPT = "Inspect the operating system without looking up programs, then read the owned file."
ANSWER = "The saved batch has completed both read-only steps."
FILE = "owned.txt"
CONTENTS = "OWNED_SAVED_BATCH_READ\n"
CALLS = (
    call("first-inventory", "inspect_environment", {"programs": []}),
    call("second-read", "read_file", {"path": FILE}),
)
FIRST, SECOND = (proposal["id"] for proposal in CALLS)
CONTINUE = "chat.outcome.resume"
HEADING = "工具批次中断"


def seed_and_interrupt(library, root, port):
    sdk = SDK(library)
    catalog = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert catalog
    try:
        listed = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert listed["ok"], listed
        identity, = (Path(row["directory"]).resolve() for row in listed["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(catalog)
    assert identity.is_relative_to(root / "data"), identity

    @Approval
    def deny(_, name, _arguments):
        print(f"Unexpected approval requested for {name!r}", file=sys.stderr, flush=True)
        return 0

    @HookEvent
    def stop_after_commit(_, name, body):
        if name == b"tool.finalized" and body == FIRST.encode():
            # This event follows durable pairing and precedes admission of the
            # next sibling. The first tool is outside the parallel-read group.
            os.kill(os.getpid(), signal.SIGKILL)

    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        model = dict(id=MODEL, name="Owned saved-batch model", model=MODEL, protocolName="chat",
                     endpoint=f"http://127.0.0.1:{port}/v1", authentication="none", maxOutput=256)
        config = sdk.get(store, "config.save", revision=0, providers=[], models=[model])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned saved batch", os.fsencode(root / "work"))
        sdk.get(store, "chats.update", id=CHAT, field="model", value=MODEL)
        sdk.get(store, "permissions.set", chat=CHAT, mode="request")
        settings = sdk.get(store, "config.model", id=MODEL, revision=config["revision"])
        settings.update(desktop_native_round_budget=True, desktop_tools="ask", stream=True,
                        show_reasoning=True, timeout_ms=10000)
        native = sdk.lib.dc_run_native_message_with_knowledge
        native.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p,
                           C.POINTER(Hooks), C.c_char_p, C.POINTER(C.c_int), C.c_void_p]
        native.restype = C.c_void_p
        hooks = Hooks(None, stop_after_commit, deny, Cancel())
        print(identity, flush=True)
        result = sdk.take(native(store, CHAT.encode(), wire(settings), PROMPT.encode(),
                                 C.byref(hooks), b"", C.byref(C.c_int()), None))
        raise AssertionError(f"worker returned before the first durable receipt: {result}")
    finally:
        sdk.lib.dc_close(store)


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        with peer.lock:
            peer.request_count += 1
            step = peer.request_count
        try:
            assert step == 1 or (step == 2 and peer.clicked.is_set()), f"unexpected request {step}"
            assert self.path == "/v1/chat/completions", self.path
            assert self.headers.get("Authorization") is None and self.headers.get("x-api-key") is None
            size = int(self.headers["Content-Length"])
            assert 0 < size <= 512 * 1024, size
            request = json.loads(self.rfile.read(size))
            assert request["model"] == MODEL and request["stream"] is True
            messages = request["messages"]
            assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT], messages
            proposals = [c for m in messages for c in m.get("tool_calls", [])]
            receipts = [(m["tool_call_id"], m["content"]) for m in messages if m["role"] == "tool"]
            if step == 1:
                assert not proposals and not receipts
                names = {row["function"]["name"] for row in request["tools"]}
                assert {row["function"]["name"] for row in CALLS} <= names, names
                delta = dict(role="assistant", tool_calls=[dict(row, index=i) for i, row in enumerate(CALLS)])
                body = chunk(delta) + chunk({}, "tool_calls")
            else:
                assert proposals == list(CALLS), proposals
                assert [call_id for call_id, _ in receipts] == [FIRST, SECOND], receipts
                assert receipts[0][1] == peer.first_receipt, receipts
                read = json.loads(receipts[1][1])
                assert read["text"] == CONTENTS and read["path"] == FILE, read
                body = chunk(dict(role="assistant", content=ANSWER)) + chunk({}, "stop")
            body += b"data: [DONE]\n\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.close_connection = True


def snapshot(identity):
    uri = (identity / "conversations.sqlite").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        db.execute("BEGIN")
        state, = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
        runs = db.execute("SELECT id,status,profile FROM run_records WHERE chat=?", (CHAT,)).fetchall()
        tools = db.execute(
            "SELECT id,run,call_id,name,proposal,arguments,result,result_sequence,stage,outcome,started,grant_id "
            "FROM tool_records WHERE chat=? ORDER BY id", (CHAT,),
        ).fetchall()
        assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        assert db.execute("SELECT mode FROM chat_permission_modes WHERE chat=?", (CHAT,)).fetchone() == (
            "request",
        )
    uri = (identity / "trajectory.sqlite").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        starts = [(run, json.loads(body)) for run, body in db.execute(
            "SELECT segments.run,events.body FROM events JOIN segments ON segments.id=events.segment "
            "WHERE events.kind='tool.start' ORDER BY events.id"
        )]
    return json.loads(state), runs, tools, starts


@contextmanager
def native(executable, driver, root, env):
    log = root / "app.log"
    with log.open("wb") as output:
        process = subprocess.Popen([executable, "--data-dir", root / "data"], cwd=root,
                                   env=env, stdout=output, stderr=output)
        try:
            def ax(*args):
                assert process.poll() is None, f"owned app exited with {process.returncode}"
                result = subprocess.run([driver, str(process.pid), *args], text=True,
                                        env=env, cwd=root, capture_output=True, timeout=5)
                return result

            yield ax
        except Exception:
            print(log.read_text(errors="replace")[-6000:], file=sys.stderr)
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)


def exercise(executable, library, driver, root, env, peer, baseline):
    def request_count(expected):
        assert not peer.errors, peer.errors
        assert peer.request_count == expected, (peer.request_count, expected)

    stopped = subprocess.run(
        [sys.executable, "-Bu", __file__, "--seed-worker", library, root, str(peer.server_port)],
        env=env, cwd=root, text=True, capture_output=True, timeout=20,
    )
    assert stopped.returncode == -signal.SIGKILL, stopped
    assert not stopped.stderr, stopped.stderr
    identity = Path(stopped.stdout.strip())
    assert identity.is_relative_to(root / "data") and identity.is_dir(), identity
    request_count(1)
    saved = snapshot(identity)
    state, runs, tools, starts = saved
    assert state["active"] and state["rounds"] == 1
    assert not any(state.get(key) for key in ("pending", "pending_operation", "sealed", "parallel_reads", "repair"))
    run = state["_dunlin_run"]
    assert runs == [(run, "running", state["_dunlin_profile"])], runs
    messages = state["messages"]
    proposal, receipt = messages[-2:]
    assert proposal["tool_calls"] == list(CALLS), proposal
    assert receipt["tool_call_id"] == FIRST and json.loads(receipt["content"])["programs"] == [], receipt
    first, second = tools
    assert first[1:10] == (run, FIRST, "inspect_environment", len(messages) - 2,
                            CALLS[0]["function"]["arguments"], receipt["content"],
                            len(messages) - 1, "committed", "completed"), first
    assert second[1:] == (run, SECOND, "read_file", len(messages) - 2,
                          CALLS[1]["function"]["arguments"], None, None,
                          "proposed", None, None, None), second
    assert starts == [(run, FIRST)], starts
    peer.first_receipt = receipt["content"]
    print(f"SIGKILL after durable {FIRST}; {SECOND} only proposed; run={run}; model requests=1", flush=True)

    def view(ax, predicate, description, expected_requests=None):
        last = ""
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            assert not peer.errors, peer.errors
            if expected_requests is not None:
                request_count(expected_requests)
            result = ax("dump")
            last = result.stdout or result.stderr
            assert not any(marker in last for marker in APPROVAL_MARKERS), last
            if result.returncode == 0 and predicate(last):
                return last
            time.sleep(.1)
        raise AssertionError(f"Timeout waiting for {description}. Last AX dump:\n{last}")

    def button(dump, identifier):
        return any("AXButton" in line.split() and identifier in line.split() for line in dump.splitlines())

    def press(ax, identifier):
        result = ax("press", identifier)
        assert (result.returncode, result.stdout.strip()) == (0, "0"), (identifier, result)

    def assert_idle(ax):
        until = time.monotonic() + 2
        last = ""
        while time.monotonic() < until:
            request_count(1)
            result = ax("dump")
            assert result.returncode == 0, result
            last = result.stdout
            assert PROMPT in last and not any(marker in last for marker in APPROVAL_MARKERS), last
            assert snapshot(identity) == saved
            if baseline:
                assert not button(last, CONTINUE) and not button(last, "chat.outcome.retry"), last
                assert not any(" AXButton " in line and "继续本轮" in line for line in last.splitlines()), last
            time.sleep(.1)
        return last

    with native(executable, driver, root, env) as ax:
        row = f"chat.row.{CHAT}"
        view(ax, lambda dump: row in dump, row, 1)
        press(ax, row)
        view(ax, lambda dump: PROMPT in dump and "chat.input" in dump, "original saved chat", 1)
        if not baseline:
            view(ax, lambda dump: button(dump, CONTINUE) and HEADING in dump, "inline Continue", 1)
        before_click = assert_idle(ax)
        request_count(1)
        if baseline:
            print("BASELINE: original chat visible, no inline Continue, zero cold-open requests or dispatches.")
        else:
            assert button(before_click, CONTINUE) and HEADING in before_click, before_click
            print("CANDIDATE: inline Continue visible, zero pre-click requests or dispatches.", flush=True)
            peer.clicked.set()
            press(ax, CONTINUE)
            view(ax, lambda dump: ANSWER in dump and "chat.stop" not in dump, "completed reply")
            request_count(2)
            finished, final_runs, final_tools, final_starts = snapshot(identity)
            assert not finished["active"] and not finished.get("pending") and finished["rounds"] == 2
            assert finished["_dunlin_run"] == run
            assert final_runs == [(run, "completed", state["_dunlin_profile"])], final_runs
            assert finished["messages"][:len(messages)] == messages
            added, reply = finished["messages"][len(messages):]
            assert added["tool_call_id"] == SECOND and reply["content"] == ANSWER, (added, reply)
            unchanged, completed = final_tools
            assert unchanged == first and completed[:6] == second[:6], final_tools
            assert completed[6:10] == (added["content"], len(messages), "committed", "completed"), completed
            assert completed[-1] is None and final_starts == [(run, FIRST), (run, SECOND)], final_starts
            print(f"PASS same run {run}; one post-click model request; tool starts {final_starts}", flush=True)

    request_count(1 if baseline else 2)
    assert sorted(p.name for p in (root / "work").iterdir()) == [FILE]
    assert (root / "work" / FILE).read_text() == CONTENTS


def main():
    if len(sys.argv) == 5 and sys.argv[1] == "--seed-worker":
        _, _, library, root, port = sys.argv
        seed_and_interrupt(Path(library), Path(root), int(port))
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("ax_driver", type=Path)
    parser.add_argument("--stage", type=Path, help="parent directory for automatically cleaned fixture state")
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    if sys.platform != "darwin" or not __debug__:
        parser.error("requires macOS and enabled Python assertions")
    macos = args.app.resolve(strict=True) / "Contents" / "MacOS"
    executable = (macos / "Dunlin Copilot").resolve(strict=True)
    library = (macos / "Dunlin Copilot.debug.dylib").resolve(strict=True)
    driver = args.ax_driver.resolve(strict=True)
    for artifact in (executable, library, driver):
        print(f"SHA-256 {sha256(artifact.read_bytes()).hexdigest()} {artifact}", flush=True)

    with TemporaryDirectory(prefix="dunlin-native-saved-batch-", dir=args.stage) as scratch, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        root = Path(scratch).resolve()
        (root / "OWNER").write_text("macos_native_saved_batch_resume.py fixture\n")
        for directory in ("data", "work", "home", "tmp"):
            (root / directory).mkdir(mode=0o700)
        (root / "work" / FILE).write_text(CONTENTS)
        env = dict(HOME=str(root / "home"), CFFIXED_USER_HOME=str(root / "home"),
                   TMPDIR=str(root / "tmp"), PATH="/usr/bin:/bin:/usr/sbin:/sbin",
                   LANG="en_US.UTF-8", NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        for key in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"):
            env[key] = env[key.lower()] = "http://127.0.0.1:1"
        peer.request_count, peer.errors, peer.lock, peer.clicked = 0, [], Lock(), Event()
        thread = Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(executable, library, driver, root, env, peer, args.baseline)
        finally:
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
