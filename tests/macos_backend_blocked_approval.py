"""Verify the result of a manually approved command on a macOS backend.

Use an extracted Release app, the archived macOS open.swift and approval-ax.swift
drivers, and a normal desktop test SDK. Supply --interactive to start the owned
fixture and wait for a human to approve its one shell proposal in the native app.
No approval action is sent by the driver. The default case uses a fixed no-op.
With --guest-template the fixed command writes a marker in the fixture workspace.
"""
import argparse
from contextlib import closing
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
import time

from desktop_skill_draft_management import SDK


CHAT = "owned-backend-approval"
CALL = "owned-backend-noop"
PROMPT = "Check the command environment with the owned no-op fixture."
COMMAND = {"command": "true"}
BACKEND = "macOS workspace execution requires a configured Dunlin guest"
BANNER = "命令未运行。任意命令需要独立的 macOS 虚拟机"
SUMMARY = "命令未运行，尚未配置独立的 macOS 虚拟机，本轮未完成。"
EFFECT_NAME = "owned-guest-effect.txt"
EFFECT_TEXT = "DUNLIN_GUEST_WORKTREE_PROOF"
GUEST_COMMAND = {
    "command": f"printf '%s\\n' {EFFECT_TEXT} >> {EFFECT_NAME} && cat {EFFECT_NAME}"
}
GUEST_RESULT = f"exit_code=0\n{EFFECT_TEXT}\n"
FINAL_REPLY = "Owned guest result received."


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.server.requests += 1
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        latest = request["messages"][-1]
        if (self.path != "/v1/chat/completions" or
                request.get("model") != "backend-approval-fixture" or not request.get("stream")):
            self.send_error(400)
            return
        if (self.server.requests == 1 and latest.get("role") == "user" and
                latest.get("content") == PROMPT):
            call = dict(id=CALL, index=0, type="function",
                        function=dict(name="shell", arguments=json.dumps(self.server.command)))
            delta, finish = dict(tool_calls=[call]), "tool_calls"
        elif (self.server.command == GUEST_COMMAND and self.server.requests == 2 and
              latest.get("role") == "tool" and latest.get("tool_call_id") == CALL and
              latest.get("content") == GUEST_RESULT):
            delta, finish = dict(content=FINAL_REPLY), "stop"
        else:
            self.send_error(400)
            return
        frame = dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])
        body = b"data: " + json.dumps(frame).encode() + b"\n\ndata: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def wait(predicate, label, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if value := predicate():
            return value
        time.sleep(0.15)
    raise AssertionError(label)


def seed(sdk_path, data, workspace, endpoint):
    sdk = SDK(sdk_path)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        identities = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert identities["ok"]
        selected = [row for row in identities["data"] if row["selected"]]
        if len(selected) != 1 or Path(selected[0]["directory"]).resolve(strict=True) != data:
            raise ValueError("the fixture identity does not own the isolated data directory")
    finally:
        sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        model = dict(id="owned-model", name="Owned model", endpoint=endpoint,
                     model="backend-approval-fixture", protocolName="chat",
                     authentication="none", maxOutput=256)
        sdk.get(store, "config.save", revision=0, providers=[], models=[model])
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned backend approval",
                                   os.fsencode(workspace))
        sdk.get(store, "chats.update", id=CHAT, field="model", value=model["id"])
        sdk.get(store, "trace.config", enabled=True, capture=False)
    finally:
        sdk.lib.dc_close(store)


def no_backend(data):
    for name in ("command-environment-path", "workspace-guest-template"):
        if os.path.lexists(data / name):
            raise ValueError("the isolated app must not have a configured command environment")


def checked_guest(template, stage):
    template = template.expanduser().resolve(strict=True)
    info = template.stat()
    marker = (template / "installed").lstat()
    if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.geteuid() or
            stat.S_IMODE(info.st_mode) != 0o700 or not stat.S_ISREG(marker.st_mode) or
            marker.st_uid != os.geteuid() or marker.st_nlink != 1 or
            not marker.st_mode & 0o400 or marker.st_mode & 0o7133 or
            not 1 <= marker.st_size <= 256):
        raise ValueError("guest needs its private owned directory and a real installed marker")
    if (info.st_dev != stage.parent.stat().st_dev or
            template.is_relative_to(stage) or stage.is_relative_to(template)):
        raise ValueError("guest and isolated stage must be disjoint on the same volume")
    return template


def settled_guest_operation(data):
    journal = data / "workspace-guest" / "journal"
    starts = [entry for entry in journal.iterdir() if entry.name.startswith("start-")]
    assert len(starts) == 1 and re.fullmatch(r"start-[0-9a-f]{64}", starts[0].name), starts
    (start,) = starts
    receipt = start.read_bytes()
    assert len(receipt) == 21 and receipt.startswith(b"DGO\x01") and receipt.endswith(b"S")
    return start.name, receipt.hex()


def run_finished(data, run):
    with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        return db.execute(
            "SELECT 1 FROM run_records WHERE id=? AND status='completed' AND finished IS NOT NULL",
            (run,),
        ).fetchone()


def read_row(data):
    with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        rows = db.execute(
            """SELECT t.id,t.stage,t.outcome,t.result,t.arguments,t.name,t.run,t.grant_id,
                      g.allowed,g.status,g.args
                 FROM tool_records t JOIN grant_records g ON g.id=t.grant_id
                WHERE t.chat=? AND t.call_id=? AND g.chat=t.chat""", (CHAT, CALL)
        ).fetchall()
    assert len(rows) <= 1, rows
    return rows[0] if rows else None


def verify_trace(data, run, grant):
    with closing(sqlite3.connect((data / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        key, = db.execute("SELECT epoch FROM trace_chat_epochs WHERE chat=?", (CHAT,)).fetchone()
    with closing(sqlite3.connect((data / "trajectory.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        rows = db.execute(
            """SELECT e.body FROM events e JOIN segments s ON s.id=e.segment
                WHERE s.chat=? AND s.run=? AND e.kind='approval.decision'""", (key, run)
        ).fetchall()
    assert len(rows) == 1, rows
    decision = json.loads(rows[0][0])
    assert decision["grant"] == grant and decision["allowed"] is True
    assert decision["committed"] is True and decision["interrupted"] is False
    return decision


def exercise(stage, app, opener, driver, data, workspace, timeout, command, prior=None):
    exe = app / "Contents/MacOS/Dunlin Copilot"
    pid = int(subprocess.check_output(
        [opener, app, data, stage / "home", stage / "tmp"], text=True, timeout=20
    ))
    if pid < 2:
        raise ValueError("the fixture opener did not return the isolated application's PID")

    def owned():
        result = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], text=True, capture_output=True)
        return result.returncode == 0 and result.stdout.strip() == str(exe)

    def ax(action, *args):
        if not owned():
            raise RuntimeError("the isolated fixture application is no longer running")
        readable = action in ("dump", "activate") and not args
        draft = action == "set" and args == ("输入消息", PROMPT)
        navigation = action == "press" and len(args) == 1 and (
            args[0] in ("chat.row." + CHAT, "chat.send", "trajectory.open", "tools.open")
            or re.fullmatch(r"tools\.call\.[0-9]+", args[0])
        )
        if not (readable or draft or navigation):
            raise ValueError("the AX driver cannot interact with the approval panel")
        return subprocess.check_output([driver, str(pid), action, *args], text=True, timeout=10).strip()

    def dump():
        return ax("dump").split(" AXMenuBar ", 1)[0]

    def view(*needles):
        def found():
            snapshot = dump()
            return snapshot if all(item in snapshot for item in needles) else None
        return wait(found, repr(needles))

    def press(target):
        assert ax("press", target) == "0", target

    def settled():
        row = read_row(data)
        if row and (row[9] in ("denied", "interrupted") or (row[1], row[9]) == ("committed", "expired")):
            return row
        return None

    try:
        wait(owned, "isolated fixture application")
        view("chat.row." + CHAT)
        ax("activate")
        press("chat.row." + CHAT)
        if prior is not None:
            view(FINAL_REPLY)
            assert read_row(data) == prior
            return
        view("chat.send")
        assert ax("set", "输入消息", PROMPT) == "0"
        press("chat.send")
        review = view("approval.allowOnce", "approval.deny", str(workspace), "shell")
        pending = read_row(data)
        assert pending and (pending[1], pending[5], pending[9]) == ("awaiting", "shell", "awaiting")
        assert json.loads(pending[4]) == command and json.loads(pending[10]) == command
        assert not os.path.lexists(workspace / EFFECT_NAME)
        if command == COMMAND:
            no_backend(data)
        (stage / "review.ax").write_text(review)
        print(f"Approve the displayed command {command['command']!r} with 「仅允许这一次」.",
              flush=True)
        record = wait(settled, "no terminal command receipt was recorded", timeout)
        record_id, status, outcome, result, arguments, tool, run, grant, allowed, grant_status, granted = record
        assert (status, tool, allowed, grant_status) == ("committed", "shell", 1, "expired"), record
        assert json.loads(arguments) == json.loads(granted) == command
        if command == COMMAND:
            assert outcome == "denied" and result == BACKEND, record
            snapshot = view(BANNER, SUMMARY, "最近一步：")
            turn = snapshot.split(PROMPT, 1)[1]
            assert "命令未运行，尚未配置独立的 macOS 虚拟机" in turn.split("最近一步：", 1)[1]
            assert "未获授权" not in turn and "没有获得批准" not in turn
            (stage / "backend-blocked.ax").write_text(snapshot)
            outcome_label = "调用受阻"
        else:
            assert outcome == "completed" and result == GUEST_RESULT, record
            view(FINAL_REPLY)
            wait(lambda: run_finished(data, run), "guest run did not finish")
            outcome_label = "已完成"
        decision = verify_trace(data, run, grant)
        press("trajectory.open")
        trace = view("trajectory.segments", outcome_label)
        (stage / "trajectory.ax").write_text(trace)
        press("tools.open")
        call = f"tools.call.{record_id}"
        view(call)
        press(call)
        inspector = view(CALL, outcome_label, "单次授权", "已结束")
        (stage / "tool-record.ax").write_text(inspector)
        return record, dict(record_id=record_id, stage=status, outcome=outcome, result=result,
                            grant_state=grant_status, decision=decision)
    finally:
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "isolated application exited")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("stage", "app", "opener", "driver", "sdk"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--build-number", type=int, required=True)
    parser.add_argument("--approval-timeout", type=int, default=120)
    parser.add_argument("--interactive", action="store_true")
    parser.add_argument("--guest-template", type=Path,
                        help="already initialized private workspace guest with the service installed")
    args = parser.parse_args()
    if sys.platform != "darwin" or not args.interactive or not 1 <= args.approval_timeout <= 600:
        parser.error("requires macOS, --interactive, and a 1–600 second manual approval timeout")
    stage = args.stage.parent.resolve(strict=True) / args.stage.name
    if os.path.lexists(stage):
        parser.error("stage must be a new task-owned directory")
    template = checked_guest(args.guest_template, stage) if args.guest_template else None
    app, opener, driver, sdk_path = (
        path.resolve(strict=True) for path in (args.app, args.opener, args.driver, args.sdk)
    )
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    if (
        app.suffix != ".app" or info.get("CFBundleIdentifier") != "org.dunlin.desktop"
        or info.get("CFBundleExecutable") != "Dunlin Copilot"
        or str(info.get("CFBundleVersion")) != str(args.build_number)
    ):
        parser.error("expected an extracted Dunlin Copilot bundle matching --build-number")
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", app], check=True)
    stage.mkdir(mode=0o700)
    data, workspace = stage / "data", stage / "fixture workspace"
    for folder in (data, workspace, stage / "home", stage / "tmp"):
        folder.mkdir(mode=0o700)
    (stage / "OWNER").write_text("Native manual approval and macOS backend validation\n")
    marker = workspace / "owned-marker.txt"
    marker.write_text("OWNED_WORKSPACE_CONTENT\n")
    marker.chmod(0o400)
    command = GUEST_COMMAND if template else COMMAND
    if template:
        (data / "command-environment-path").write_text(str(template), encoding="utf-8")
    else:
        workspace.chmod(0o500)
    try:
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
            server.requests = 0
            server.command = command
            seed(sdk_path, data, workspace, f"http://127.0.0.1:{server.server_port}/v1")
            if not template:
                no_backend(data)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                record, receipt = exercise(stage, app, opener, driver, data, workspace,
                                           args.approval_timeout, command)
                if template:
                    effect = workspace / EFFECT_NAME
                    assert not effect.is_symlink() and effect.read_bytes() == (EFFECT_TEXT + "\n").encode()
                    original = effect.stat()
                    operation = settled_guest_operation(data)
                    exercise(stage, app, opener, driver, data, workspace, args.approval_timeout,
                             command, prior=record)
                    current = effect.stat()
                    assert (current.st_ino, current.st_mtime_ns) == (original.st_ino, original.st_mtime_ns)
                    assert not effect.is_symlink() and effect.read_bytes() == (EFFECT_TEXT + "\n").encode()
                    assert settled_guest_operation(data) == operation
                    receipt["guest_operation"] = dict(name=operation[0], receipt_hex=operation[1])
                assert server.requests == (2 if template else 1), server.requests
            finally:
                server.shutdown()
                thread.join()
        if template:
            assert {p.name for p in workspace.iterdir()} == {marker.name, EFFECT_NAME}
        else:
            no_backend(data)
            assert tuple(workspace.iterdir()) == (marker,)
        assert not marker.is_symlink() and marker.read_text() == "OWNED_WORKSPACE_CONTENT\n"
    finally:
        # Restore write permission only on the task-owned fixture directory for cleanup.
        workspace.chmod(0o700)
    (stage / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print("PASS human approval, configured guest effect, and cold no-replay." if template else
          "PASS human approval, committed backend refusal and unchanged isolated fixture workspace.")


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run this harness with Python assertions enabled.")
    main()
