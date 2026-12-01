"""Operator acceptance of Xcode success or cancellation in a configured macOS guest."""
import argparse
from contextlib import closing, contextmanager
import hashlib
import http.server
import json
import os
from pathlib import Path
import plistlib
import re
import signal
import sqlite3
import stat
import subprocess
import sys
import threading

from desktop_skill_draft_management import SDK
from macos_backend_blocked_approval import checked_guest, wait

CHAT = "owned-guest-xcode"
MODEL = "owned-xcode-model"
BUILD = {"executable": "/usr/bin/xcodebuild", "argv": [
    "-scheme", "OwnedProbe", "-configuration", "Debug",
    "-derivedDataPath", "BuildSpace", "build"], "timeout_ms": 240_000}
STATES = ("running", "cancelling", "completed", "failed", "cancelled", "unknown")
PRODUCT = Path("BuildSpace/Build/Products/Debug/OwnedProbe")
MARKER = b"DUNLIN_OWNED_XCODE_PROBE"
JOB_ID = re.compile(r"[0-9a-f]{64}")
SIGNED_IMAGES = {
    "MacOS/Dunlin Copilot": "ee2700fb246179782cdcee7c19110cb3369745823604d368c46e080309d21aa9",
    "Helpers/dunlin-workspace-guest-job": "a8c5832f690e0e9be435f4ef1a80a0b956b8c514767d89d10a12dc23200f3799",
}


def signed_bundle_identity(index):
    if index is None:
        return 95, SIGNED_IMAGES
    candidate = json.loads(index.read_text(encoding="utf-8"))
    build = candidate["build"]
    images = candidate["signed_images"]
    required_images = set(SIGNED_IMAGES)
    allowed_images = required_images | {"MacOS/dunlin"}
    if (type(build) is not int or build < 1 or not isinstance(images, dict) or
            not required_images <= images.keys() <= allowed_images or any(
                not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest)
                for digest in images.values())):
        raise ValueError("invalid signed candidate image lock")
    return build, images


def verify_signed_bundle(app, build, images):
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    if (app.suffix != ".app" or info.get("CFBundleIdentifier") != "org.dunlin.desktop"
            or info.get("CFBundleExecutable") != "Dunlin Copilot" or str(info.get("CFBundleVersion")) != str(build)):
        raise ValueError(f"expected the extracted Build {build} Dunlin Copilot bundle")
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", app], check=True)
    for path, digest in images.items():
        if hashlib.sha256((app / "Contents" / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"expected the Developer ID Build {build} image for {path}")


def rows(data, sql, params):
    database = (data / "conversations.sqlite").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(database, uri=True)) as db:
        return db.execute(sql, params).fetchall()


def grant(data, call, name, args):
    records = rows(data, """
        SELECT t.name,t.arguments,t.stage,t.outcome,g.args,g.allowed,g.status
          FROM tool_records t JOIN grant_records g ON t.grant_id=g.id AND t.chat=g.chat
         WHERE t.chat=? AND t.call_id=?""", (CHAT, call))
    if not records:
        return None
    (record,) = records
    tool, actual, stage, outcome, approved, allowed, status = record
    assert tool == name and json.loads(actual) == json.loads(approved) == args, record
    return stage, outcome, allowed, status


def job(data, job_id):
    (row,) = rows(data, """
        SELECT state,exit_code,first_byte,next_byte,output FROM process_jobs
        WHERE scope=? AND id=?""", (CHAT, job_id))
    state, code, first, end, output = row
    return STATES[state], code, first, end, output


def terminal_job(data, job_id):
    result = job(data, job_id)
    return result if result[0] not in ("running", "cancelling") else None


class Model:
    def __init__(self):
        self.current = None
        self.errors = []
        self.requests = 0
        self.lock = threading.Lock()

    def arm(self, prompt, name, args, verify):
        call = "owned-xcode-" + name
        reply = "Owned Xcode receipt: " + name
        with self.lock:
            assert self.current is None and not self.errors, self.errors
            self.current = (prompt, name, args, verify, call, reply, False)
        return call, reply

    def response(self, path, request):
        with self.lock:
            self.requests += 1
            assert path == "/v1/chat/completions" and self.current is not None
            assert request["model"] == MODEL and request["stream"] is True
            prompt, name, args, verify, call, reply, proposed = self.current
            messages = request["messages"]
            user = next(message for message in reversed(messages) if message["role"] == "user")
            assert user["content"] == prompt, user
            latest = messages[-1]
            if not proposed:
                assert latest == user
                assert any(tool["function"]["name"] == name for tool in request["tools"]), name
                delta = dict(tool_calls=[dict(id=call, index=0, type="function",
                    function=dict(name=name, arguments=json.dumps(args)))])
                finish = "tool_calls"
                self.current = (prompt, name, args, verify, call, reply, True)
            else:
                assert latest["role"] == "tool" and latest["tool_call_id"] == call, latest
                verify(json.loads(latest["content"]))
                delta, finish = dict(content=reply), "stop"
                self.current = None
            frame = dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])
            return b"data: " + json.dumps(frame).encode() + b"\n\ndata: [DONE]\n\n"


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        fixture = self.server.fixture
        try:
            length = int(self.headers["Content-Length"])
            assert 0 < length <= 1024 * 1024
            body = fixture.response(self.path, json.loads(self.rfile.read(length)))
        except (AssertionError, KeyError, TypeError, ValueError, StopIteration) as error:
            with fixture.lock:
                fixture.errors.append(f"{self.path}: {error!r}")
            self.send_error(400)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def seed(sdk_path, data, workspace, port):
    sdk = SDK(sdk_path)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        identities = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert identities["ok"]
        (identity,) = (Path(row["directory"]).resolve(strict=True) for row in identities["data"]
                       if row["selected"])
        assert identity == data, identity
    finally:
        sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        model = dict(id=MODEL, name="Owned Xcode model", endpoint=f"http://127.0.0.1:{port}/v1",
                     model=MODEL, protocolName="chat", authentication="none", maxOutput=512)
        sdk.get(store, "config.save", revision=0, providers=[], models=[model])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned Xcode guest",
                                   os.fsencode(workspace))
        sdk.get(store, "chats.update", id=CHAT, field="model", value=MODEL)
    finally:
        sdk.lib.dc_close(store)


def seed_workspace(workspace, case):
    source = workspace / "Sources/OwnedProbe"
    source.mkdir(parents=True)
    (workspace / ".swiftpm/xcode").mkdir(parents=True)
    delay = "import Foundation\nThread.sleep(forTimeInterval: 120)\n" if case == "cancel" else ""
    (workspace / "Package.swift").write_text(
        "// swift-tools-version: 5.9\nimport PackageDescription\n" + delay
        + 'let package = Package(name: "OwnedProbe", targets: [.executableTarget(name: "OwnedProbe")])\n')
    (source / "main.swift").write_bytes(b'print("' + MARKER + b'")\n')


def snapshot(root, *, exclude_output=False):
    def walk(directory):
        for entry in sorted(directory.iterdir()):
            if exclude_output and entry == root / "BuildSpace":
                continue
            path = str(entry.relative_to(root))
            info = entry.lstat()
            if stat.S_ISDIR(info.st_mode):
                yield path, (info.st_ino, info.st_mode)
                yield from walk(entry)
            elif stat.S_ISLNK(info.st_mode):
                yield path, (info.st_ino, info.st_mode, os.readlink(entry))
            else:
                assert stat.S_ISREG(info.st_mode), entry
                yield path, (info.st_ino, info.st_mode, info.st_mtime_ns,
                             hashlib.sha256(entry.read_bytes()).hexdigest())
    return dict(walk(root))


@contextmanager
def application(app, opener, driver, stage):
    executable = app / "Contents/MacOS/Dunlin Copilot"
    command = [str(opener), str(app), str(stage / "data"), str(stage / "home"), str(stage / "tmp")]
    running = subprocess.check_output(["ps", "-axo", "comm="], text=True).splitlines()
    assert str(executable) not in {line.strip() for line in running}, "fixture app copy is already running"
    pid = int(subprocess.check_output(command, text=True, timeout=20))
    assert pid > 1

    def owned():
        result = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], text=True, capture_output=True)
        return result.returncode == 0 and result.stdout.strip() == str(executable)

    def ax(action, *args):
        assert owned(), "native fixture process changed"
        readable = action in ("dump", "activate") and not args
        navigation = action == "press" and args in (("chat.row." + CHAT,), ("chat.send",))
        draft = action == "set" and len(args) == 2 and args[0] == "输入消息" and args[1] in PROMPTS
        if not (readable or navigation or draft):
            raise ValueError("AX cannot act on approval controls")
        return subprocess.check_output([driver, str(pid), action, *args], text=True, timeout=10).strip()

    def view(*needles):
        def find():
            current = ax("dump").split(" AXMenuBar ", 1)[0]
            return current if all(needle in current for needle in needles) else None
        return wait(find, repr(needles), 20)

    try:
        wait(owned, "owned isolated application")
        view("chat.row." + CHAT)
        ax("activate")
        assert ax("press", "chat.row." + CHAT) == "0"

        def send(prompt):
            view("chat.send")
            assert ax("set", "输入消息", prompt) == "0"
            assert ax("press", "chat.send") == "0"

        yield view, send
    finally:
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "owned application exited")


START_PROMPT = "Start the one owned Xcode guest build."
CANCEL_PROMPT = "Request cancellation of the one owned Xcode guest build."
STATUS_PROMPT = "Read back the terminal state of the one owned Xcode guest build."
PROMPTS = (START_PROMPT, CANCEL_PROMPT, STATUS_PROMPT)


def approved_turn(model, view, send, stage, prompt, tool, args, verify, preapproval, timeout):
    data, workspace = stage / "data", stage / "workspace"
    call, reply = model.arm(prompt, tool, args, verify)
    send(prompt)
    review = view("approval.allowOnce", "approval.deny", str(workspace), tool)
    assert grant(data, call, tool, args) == ("awaiting", None, 0, "awaiting")
    preapproval()
    (stage / (tool + "-pending.ax")).write_text(review)
    print(f"Review {tool} {json.dumps(args)} and click 「仅允许这一次」.", flush=True)

    def settled():
        current = grant(data, call, tool, args)
        if current and current[3] not in ("awaiting", "issued_once") and current[0] in (
            "committed", "denied", "unknown", "interrupted", "not_executed"
        ):
            return current
        return None

    assert wait(settled, "operator approval did not settle", timeout) == (
        "committed", "completed", 1, "expired")
    view(reply)
    return reply


def command_receipt(path, settlement):
    raw = path.read_bytes()
    assert len(raw) == 21 and raw.startswith(b"DGO\x01") and raw[-1:] == settlement
    return raw.hex()


def verify_effects(case, workspace, journal, job_id, record, original):
    state, code, first, end, output = record
    start = journal / ("start-" + job_id)
    batch = journal / ("batch-" + job_id + "-00000000")
    assert [entry.name for entry in journal.glob("start-*")] == [start.name]
    assert snapshot(workspace, exclude_output=True) == original, "source changed"
    if case == "success":
        assert state == "completed" and code == 0 and end > first
        assert b"** BUILD SUCCEEDED **" in output, output[-2000:]
        product = workspace / PRODUCT
        assert product.is_file() and not product.is_symlink()
        assert product.stat().st_mode & 0o100 and MARKER in product.read_bytes()
        raw = batch.read_bytes()
        assert len(raw) == 11 and raw[:6] == b"DLWB\0\x01" and raw[-1:] == b"A"
        assert int.from_bytes(raw[6:10], "little") > 0
        return {"start": command_receipt(start, b"S"), "batch": raw.hex()}
    assert state == "unknown" and code == -1, record
    assert not os.path.lexists(batch), "an interrupted guest started publication"
    target = workspace / "BuildSpace"
    assert not target.is_symlink() and (not target.exists() or not any(target.iterdir()))
    return {"start": command_receipt(start, b"I"), "batch": None}


def exercise(case, model, app, opener, driver, stage, timeout):
    data, workspace = stage / "data", stage / "workspace"
    journal = data / "workspace-guest/journal"
    original = snapshot(workspace)
    admitted = {}

    def submitted(value):
        assert value["state"] == "submitted", value
        assert JOB_ID.fullmatch(value["job_id"]), value
        admitted.update(value)

    def not_started():
        assert rows(data, "SELECT id FROM process_jobs", ()) == []
        assert not list(journal.glob("start-*"))
        assert snapshot(workspace) == original

    with application(app, opener, driver, stage) as (view, send):
        approved_turn(model, view, send, stage, START_PROMPT, "job_start", BUILD,
                      submitted, not_started, timeout)
        job_id = admitted["job_id"]
        if case == "cancel":
            start = journal / ("start-" + job_id)

            def active_guest():
                if not start.is_file():
                    return False
                raw = start.read_bytes()
                return (len(raw) == 20 and raw.startswith(b"DGO\x01")
                        and job(data, job_id)[0] == "running")

            wait(active_guest, "Xcode guest operation did not reach active reservation", 90)

            def cancel_result(value):
                assert value["job_id"] == job_id and value["state"] in ("cancelling", "unknown"), value

            approved_turn(model, view, send, stage, CANCEL_PROMPT, "job_cancel", {"job_id": job_id},
                          cancel_result, lambda: assert_active(active_guest), timeout)

        result = wait(lambda: terminal_job(data, job_id), "job did not reach terminal state", 260)
        effects = verify_effects(case, workspace, journal, job_id, result, original)
        after = snapshot(workspace)

        def status_result(value):
            assert value["job_id"] == job_id and value["state"] == result[0], value
            if case == "success":
                assert value["exit_code"] == 0, value

        _, reply = model.arm(STATUS_PROMPT, "job_status", {"job_id": job_id}, status_result)
        send(STATUS_PROMPT)
        view(reply)
        (stage / "job-output.log").write_bytes(result[4])

    with application(app, opener, driver, stage) as (view, _):
        view(reply)
        assert job(data, job_id) == result
        assert snapshot(workspace) == after
        assert verify_effects(case, workspace, journal, job_id, result, original) == effects

    with model.lock:
        assert not model.errors and model.current is None, model.errors
        assert model.requests == (4 if case == "success" else 6), model.requests
    return dict(case=case, job_id=job_id, state=result[0], exit_code=result[1], effects=effects)


def assert_active(check):
    assert check(), "Xcode task settled before the operator reviewed cancellation"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("stage", "app", "opener", "driver", "sdk"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--case", required=True, choices=("success", "cancel"))
    parser.add_argument("--guest-template", required=True, type=Path)
    parser.add_argument("--interactive", action="store_true")
    parser.add_argument("--approval-timeout", type=int, default=75)
    parser.add_argument("--candidate-index", type=Path, help="signed artifact and image lock; default is Build 95")
    args = parser.parse_args()
    if sys.platform != "darwin" or not __debug__ or not args.interactive or not 1 <= args.approval_timeout <= 90:
        parser.error("requires macOS, assertions, --interactive, and a 1–90 second manual approval timeout")
    stage = args.stage.parent.resolve(strict=True) / args.stage.name
    if os.path.lexists(stage):
        parser.error("stage must be a new task-owned directory")
    guest = checked_guest(args.guest_template, stage)
    app, opener, driver, sdk = (
        path.resolve(strict=True) for path in (args.app, args.opener, args.driver, args.sdk)
    )
    try:
        verify_signed_bundle(app, *signed_bundle_identity(args.candidate_index))
    except (KeyError, TypeError, ValueError) as error:
        parser.error(str(error))

    stage.mkdir(mode=0o700)
    (stage / "OWNER").write_text("Native Xcode guest operator fixture\n")
    data, workspace = stage / "data", stage / "workspace"
    for directory in (data, workspace, stage / "home", stage / "tmp"):
        directory.mkdir(mode=0o700)
    seed_workspace(workspace, args.case)
    (data / "command-environment-path").write_text(str(guest), encoding="utf-8")
    model = Model()
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.fixture = model
        seed(sdk, data, workspace, server.server_port)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            result = exercise(args.case, model, app, opener, driver, stage, args.approval_timeout)
        finally:
            server.shutdown()
            thread.join()
            (stage / "model-evidence.json").write_text(
                json.dumps(dict(requests=model.requests, errors=model.errors), indent=2) + "\n")
    (stage / "receipt.json").write_text(json.dumps(result, indent=2) + "\n")
    print("PASS native Xcode guest verification", result)


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run with Python assertions enabled.")
    main()
