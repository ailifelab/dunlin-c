#!/usr/bin/env python3
"""Exercise Steer and FIFO Send through the actual macOS app's AX controls.

Pass the Xcode-built app (bundle or executable), a matching desktop SDK dylib
for seeding, and an AX driver built from tests/macos_accessibility.swift.
Run in an Accessibility-enabled macOS login session. The fixture launches
and terminates its own app processes with private state and a loopback model.
"""
import argparse
from contextlib import closing, contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Lock, Thread
import time

from desktop_skill_draft_management import SDK, wire


CHAT = "owned-native-steer"
MODEL = "owned-native-steer-model"
ORIGINAL = "Inspect the owned fixture folder."
STEER = "Apply the interim observation to this answer."
FIFO = ("Send the first queued follow-up.", "Send the second queued follow-up.")
ANSWERS = ("Owned inspection complete.", "Owned first follow-up complete.",
           "Owned second follow-up complete.")
FILE = "owned-sample.txt"
CONTENTS = "OWNED_NATIVE_STEER_READ_RESULT\n"
TOOLS = (
    ("owned-list", "list_files", {"path": "."}, FILE),
    ("owned-read", "read_file", {"path": FILE}, CONTENTS.strip()),
)
APPROVAL_MARKERS = ("chat.approval.", "approval.allowOnce", "approval.deny",
                    "approval.allowSession", "操作授权", "允许执行这条命令")


def chunk(delta, finish=None):
    return b"data: " + wire(dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])) + b"\n\n"


def text_occurrences(messages, marker):
    # Count model-visible text, including Chat Completions text-part arrays.
    return sum(str(row.get("content", "")).count(marker) for row in messages)


def assert_request(step, messages):
    users = [row["content"] for row in messages if row["role"] == "user"]
    if step == 1:
        assert users == [ORIGINAL], users
        assert not any(row["role"] == "tool" for row in messages), messages[-4:]
        assert text_occurrences(messages, STEER) == 0
    elif step == 2:
        assert users == [ORIGINAL, STEER], users
        assert messages[-1]["role"] == "user" and messages[-1]["content"] == STEER, messages[-6:]
        assert text_occurrences(messages, STEER) == 1, messages[-6:]
        results = [row for row in messages if row["role"] == "tool"]
        assert [row["tool_call_id"] for row in results] == [tool[0] for tool in TOOLS], results
        for row, tool in zip(results, TOOLS):
            assert tool[3] in row["content"], row
    else:
        followup = step - 3
        assert users[-1] == FIFO[followup], users
        assert text_occurrences(messages, ANSWERS[followup]) == 1, messages[-6:]
        for prompt in (ORIGINAL, *FIFO[:followup + 1]):
            assert users.count(prompt) == 1, users
        # Historical steer text cannot become an extra turn input.
        assert text_occurrences(messages, STEER) <= 1, messages[-6:]
    for prompt in FIFO[max(0, step - 2):]:
        assert text_occurrences(messages, prompt) == 0, messages[-6:]


class ChatPeer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            size = int(self.headers["Content-Length"])
            assert 0 < size <= 512 * 1024, size
            payload = json.loads(self.rfile.read(size))
            with peer.lock:
                peer.requests.append(payload)
                step = len(peer.requests)
            assert 1 <= step <= 4, f"unexpected model request {step}"
            assert self.path == "/v1/chat/completions", self.path
            assert payload["stream"] and payload["model"] == MODEL
            assert not self.headers.get("Authorization") and not self.headers.get("x-api-key")
            assert_request(step, payload["messages"])

            if step == 1:
                names = {row["function"]["name"] for row in payload["tools"]}
                assert {tool[1] for tool in TOOLS} <= names, names
                calls = [dict(index=index, id=call_id, type="function",
                              function=dict(name=name, arguments=json.dumps(args)))
                         for index, (call_id, name, args, _) in enumerate(TOOLS)]
                first = chunk(dict(role="assistant", tool_calls=calls))
                tail = chunk({}, "tool_calls")
            else:
                first = chunk(dict(role="assistant", content=ANSWERS[step - 2]))
                tail = chunk({}, "stop")
            tail += b"data: [DONE]\n\n"

            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(first) + len(tail)))
            self.end_headers()
            self.wfile.write(first)
            self.wfile.flush()
            peer.entered[step - 1].set()
            if step <= len(peer.release):
                assert peer.release[step - 1].wait(40), f"request {step} held too long"
            if not peer.stopping.is_set():
                self.wfile.write(tail)
        except Exception as error:
            if not peer.stopping.is_set():
                peer.errors.append(repr(error))
            self.close_connection = True


def seed(sdk_path, data, work, port):
    sdk = SDK(sdk_path)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        reply = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert reply["ok"], reply
        identity, = (Path(row["directory"]) for row in reply["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(catalog)
    assert identity.resolve().is_relative_to(data), identity

    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        model = dict(id=MODEL, name="Owned steer model", model=MODEL, protocolName="chat",
                     endpoint=f"http://127.0.0.1:{port}/v1", authentication="none", maxOutput=256)
        sdk.get(store, "config.save", revision=0, providers=[], models=[model])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned native steer", os.fsencode(work))
        sdk.get(store, "chats.update", id=CHAT, field="model", value=MODEL)
        sdk.get(store, "permissions.set", chat=CHAT, mode="request")
    finally:
        sdk.lib.dc_close(store)
    return identity


def snapshot(identity):
    uri = (identity / "conversations.sqlite").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True, timeout=2)) as db:
        db.execute("BEGIN")
        state, = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
        runs = db.execute("SELECT id,status FROM run_records WHERE chat=? ORDER BY rowid", (CHAT,)).fetchall()
        tools = db.execute(
            "SELECT run,call_id,name,stage,outcome,result,grant_id "
            "FROM tool_records WHERE chat=? ORDER BY id", (CHAT,)
        ).fetchall()
        queue = db.execute(
            "SELECT id,body,digest,canonical_seq,steer_run FROM chat_followups WHERE chat=? ORDER BY seq",
            (CHAT,)
        ).fetchall()
        assert db.execute("SELECT COUNT(*) FROM grant_records").fetchone() == (0,)
    return json.loads(state or "{}"), runs, tools, queue


def pending(queue):
    return [(body, target) for _, body, _, seq, target in queue if seq is None]


def assert_consumed(row, messages, text, target):
    identifier, body, digest, seq, steer_run = row
    assert body is None and digest == sha256(text.encode()).hexdigest(), row
    assert steer_run == target and seq is not None and 0 <= seq < len(messages), row
    message = messages[seq]
    assert message["role"] == "user" and message["content"] == text, message
    assert message["_dunlin_message_id"] == identifier, message
    assert message.get("_dunlin_step_input", False) is (target is not None), message
    return seq


@contextmanager
def native(executable, driver, root, data, phase):
    blocked = "http://127.0.0.1:1"
    env = dict(os.environ, HOME=str(root / "home"), CFFIXED_USER_HOME=str(root / "home"),
               TMPDIR=str(root / "tmp"), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    for key in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"):
        env[key] = env[key.lower()] = blocked
    log = root / f"{phase}.log"
    with log.open("wb") as output:
        process = subprocess.Popen([executable, "--data-dir", data], cwd=root,
                                   env=env, stdout=output, stderr=output)
        try:
            def ax(*args):
                assert process.poll() is None, f"owned app exited with {process.returncode}"
                return subprocess.run([driver, str(process.pid), *args], text=True,
                                      capture_output=True, timeout=5)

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


def exercise(executable, driver, root, data, identity, work, peer):
    def healthy():
        assert not peer.errors, peer.errors

    def wait(predicate, label):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            healthy()
            result = predicate()
            if result:
                return result
            time.sleep(.1)
        raise AssertionError(f"timed out waiting for {label}; model requests={len(peer.requests)}")

    def view(ax, *present, absent=(), draft_cleared=None):
        last = ""

        def observe():
            nonlocal last
            result = ax("dump")
            if result.returncode:
                last = result.stderr
                return None
            last = result.stdout
            assert not any(marker in last for marker in APPROVAL_MARKERS), last
            return (all(marker in last for marker in present)
                    and not any(marker in last for marker in absent)
                    and not any(draft_cleared in line for line in last.splitlines()
                                if draft_cleared and " AXTextArea " in line))

        try:
            wait(observe, present)
        except AssertionError:
            print(last[-10000:], file=sys.stderr)
            raise

    def action(ax, *args):
        result = ax(*args)
        assert (result.returncode, result.stdout.strip()) == (0, "0"), (args, result)

    def select_chat(ax):
        row = f"chat.row.{CHAT}"
        view(ax, row)
        action(ax, "press", row)
        view(ax, "chat.input", "chat.send")

    def submit(ax, button, text):
        view(ax, button)
        action(ax, "set", "输入消息", text)
        view(ax, text)
        action(ax, "press", button)
        view(ax, "chat.input", draft_cleared=text)

    def arrived(step):
        wait(peer.entered[step - 1].is_set, f"held model request {step}")
        assert len(peer.requests) == step, len(peer.requests)

    with native(executable, driver, root, data, "live") as ax:
        select_chat(ax)
        submit(ax, "chat.send", ORIGINAL)
        arrived(1)
        view(ax, "chat.stop", "chat.steer")
        state, runs, _, _ = snapshot(identity)
        original_run = state["_dunlin_run"]
        assert runs == [(original_run, "running")], runs
        for prompt in FIFO:
            submit(ax, "chat.send", prompt)
        submit(ax, "chat.steer", STEER)
        _, _, receipts, queue = snapshot(identity)
        assert pending(queue) == [(FIFO[0], None), (FIFO[1], None), (STEER, original_run)], queue
        assert len(peer.requests) == 1 and not receipts
        admitted = queue
        peer.release[0].set()

        arrived(2)
        view(ax, "chat.stop", ANSWERS[0], "已排队 2 条文字消息")
        state, runs, receipts, queue = snapshot(identity)
        assert state["_dunlin_run"] == original_run and runs == [(original_run, "running")], runs
        assert len(queue) == 3 and queue[:2] == admitted[:2], queue
        steer_row = queue[2]
        assert steer_row[0] == admitted[2][0], queue
        steer_seq = assert_consumed(steer_row, state["messages"], STEER, original_run)
        assert len(receipts) == len(TOOLS), receipts
        for row, (call_id, name, _, marker) in zip(receipts, TOOLS):
            assert row[:5] == (original_run, call_id, name, "committed", "completed"), row
            assert marker in row[5] and row[6] is None, row
        assert len(peer.requests) == 2
        peer.release[1].set()
        print("PASS one steer request followed both settled read-only tools in the original run", flush=True)

        arrived(3)
        view(ax, "chat.stop", ANSWERS[1])
        _, runs, _, queue = snapshot(identity)
        assert [status for _, status in runs] == ["completed", "running"], runs
        assert pending(queue) == [(FIFO[1], None)], queue
        assert len(peer.requests) == 3
        peer.release[2].set()
        arrived(4)
        view(ax, ANSWERS[2], "chat.send", absent=("chat.stop", "chat.followups.pending"))

        state, runs, final_receipts, queue = snapshot(identity)
        assert len({run_id for run_id, _ in runs}) == 3, runs
        assert [status for _, status in runs] == ["completed"] * 3, runs
        assert final_receipts == receipts, final_receipts
        messages = state["messages"]
        users = [row["content"] for row in messages if row["role"] == "user"]
        assert users == [ORIGINAL, STEER, *FIFO], users
        for reply in ANSWERS:
            assert sum(row["role"] == "assistant" and row.get("content") == reply
                       for row in messages) == 1, messages
        assert len(queue) == 3 and queue[2] == steer_row, queue
        assert [row[0] for row in queue] == [row[0] for row in admitted], queue
        assert assert_consumed(steer_row, messages, STEER, original_run) == steer_seq
        first_seq, second_seq = [assert_consumed(row, messages, prompt, None)
                                 for row, prompt in zip(queue, FIFO)]
        assert steer_seq < first_seq < second_seq, queue
        settled = state, runs, final_receipts, queue
        print("PASS FIFO sent each queued message once with its own completed run and history entry", flush=True)

    with native(executable, driver, root, data, "reopen") as ax:
        select_chat(ax)
        view(ax, ANSWERS[2], absent=("chat.stop", "chat.followups.pending"))
        # Leave the actual app idle briefly to catch deferred admission on startup.
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            healthy()
            assert len(peer.requests) == 4, len(peer.requests)
            time.sleep(.1)
        assert snapshot(identity) == settled
    assert len(peer.requests) == 4
    assert sorted(path.name for path in work.iterdir()) == [FILE]
    assert (work / FILE).read_text() == CONTENTS
    healthy()
    print("PASS cold reopen preserved history without an extra request, grant, or tool receipt", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("ax_driver", type=Path)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("requires macOS")
    app = args.app.resolve(strict=True)
    executable = (app / "Contents/MacOS/Dunlin Copilot" if app.suffix == ".app" else app).resolve(strict=True)
    driver = args.ax_driver.resolve(strict=True)
    sdk = args.sdk.resolve(strict=True)
    print(f"App {executable} SHA-256 {sha256(executable.read_bytes()).hexdigest()}", flush=True)

    with TemporaryDirectory(prefix="dunlin-native-chat-steer-") as scratch, \
            ThreadingHTTPServer(("127.0.0.1", 0), ChatPeer) as peer:
        root = Path(scratch).resolve()
        data, work = root / "data", root / "work"
        for directory in (data, work, root / "home", root / "tmp"):
            directory.mkdir(mode=0o700)
        (work / FILE).write_text(CONTENTS)
        identity = seed(sdk, data, work, peer.server_port)
        peer.requests, peer.errors, peer.lock = [], [], Lock()
        peer.release = [Event() for _ in range(3)]
        peer.entered = [Event() for _ in range(4)]
        peer.stopping = Event()
        thread = Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(executable, driver, root, data, identity, work, peer)
        finally:
            peer.stopping.set()
            for gate in peer.release:
                gate.set()
            peer.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
