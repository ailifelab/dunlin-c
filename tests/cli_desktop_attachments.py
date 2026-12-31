"""隔离真实桌面身份和写宿主，交替用 Command 和 SDK 验收待发区。"""
import array
from contextlib import contextmanager, closing
import ctypes as C
import fcntl
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import tempfile
import termios
from threading import Thread
import time
from uuid import uuid4
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_fixture_sqlite import isolated_sqlite

cli, library = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
P, S, I = C.c_void_p, C.c_char_p, C.c_int
body = "PRIVATE_BODY 第一行\r\n第二行\n".encode()
draft = "PRIVATE_DRAFT 原来的草稿"


def sdk_open():
    lib = C.CDLL(library)
    for name, args, result in (
            ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
            ("dc_identity_request", [P, S], P), ("dc_open", [S], P),
            ("dc_free", [P], None), ("dc_close", [P], None),
            ("dc_add_chat", [P, S, S, S], I), ("dc_workspace_request", [P, S], P),
            ("dc_read_view", [S, S], P), ("dc_chat_draft_request", [P, S], P),
            ("dc_open_chat_worker", [P, S], P), ("dc_messages", [P, S], P),
            ("dc_run_chat_followup", [P, S, S, S, S, S, P, S, C.POINTER(I), P, S, P], P)):
        func = getattr(lib, name)
        func.argtypes, func.restype = args, result
    return lib


def wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


def take(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        sdk.dc_free(ptr)


def data(ptr):
    result = take(ptr)
    assert result["ok"], result.get("error")
    return result.get("data")


def workspace(owner, op, **fields):
    return data(sdk.dc_workspace_request(owner, wire(dict(op=op, **fields))))


def followups(owner, op="list", chat="chat", **fields):
    return data(sdk.dc_chat_draft_request(owner, wire(dict(op="chat.followups." + op, chat=chat, **fields))))


def view(op, **fields):
    return data(sdk.dc_read_view(bytes(root), wire(dict(op=op, **fields))))


@contextmanager
def writer(directory=None):
    handle = sdk.dc_open(bytes(directory or root))
    assert handle
    try:
        yield handle
    finally:
        sdk.dc_close(handle)


@contextmanager
def fixture_sql():
    # Python 的 SQLite 若最后关闭，会移除系统只读连接需要的 WAL 辅助文件。
    # 故障注入和冷读断言使用独立进程，在辅助连接退出时把文件交还原生写宿主。
    with closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        try:
            yield db
        finally:
            with writer():
                db.close()


@contextmanager
def identities():
    handle = sdk.dc_identity_open(bytes(root))
    assert handle
    try:
        yield lambda op, **kw: data(sdk.dc_identity_request(handle, wire(dict(op=op, **kw))))
    finally:
        sdk.dc_identity_close(handle)


def command(args, identity="local"):
    flags = ["--identity", identity] if identity is not None else []
    return [cli, "--json", "--desktop-data", str(root), *flags, *args]


def check(args, code, actual, out, err):
    for private in (b"PRIVATE_", bytes(base), b"dataURL", b"preview", b"_owner", b"steerRun",
                    b"submission_digest", b"credential", b"127.0.0.1"):
        assert private not in out + err, (args[0], private)
    assert actual == code, (args[0], code, actual, out[:360], err[:180])
    assert out.endswith(b"\n") and len(out.splitlines()) == 1, (args[0], out[:240])
    result = json.loads(out)
    if code:
        assert result["status"] == "error" and isinstance(result["text"], str), result
    else:
        assert result["identity"] in ("local", "other") and result["count"] == len(result["items"]), result
        for row in result["items"]:
            assert set(row) in ({"id", "receipt", "version", "bytes", "attachmentCount"},
                                {"id", "name", "sha256", "width", "height", "kind", "format", "bytes"}), row
    return result


def call(*args, code=0, stdin=b"", identity="local"):
    result = subprocess.run(command(args, identity), cwd=work, input=stdin, timeout=30,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return check(args, code, result.returncode, result.stdout, result.stderr)


def interactive(*args, answer=None, code=0, callback=None):
    # 只回答本测试创建的本地待发区提示。模型运行没有审批回调。
    master, slave = os.openpty()
    try:
        with subprocess.Popen(command(args), cwd=work, stdin=slave, stderr=slave,
                              stdout=subprocess.PIPE) as proc:
            prompt = b""
            try:
                if answer is not None:
                    while not prompt.endswith(b" [y/N] "):
                        assert select.select([master], [], [], 15)[0], (args[0], prompt, proc.poll())
                        prompt += os.read(master, 2048)
                        assert len(prompt) < 2048
                    assert b"Identity local, chat " in prompt and b"model approval" not in prompt
                    if callback:
                        callback()
                    os.write(master, answer + b"\n")
                out, _ = proc.communicate(timeout=30)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
            return check(args, code, proc.returncode, out, prompt)
    finally:
        os.close(slave)
        os.close(master)


def prepare():
    with identities() as request:
        rows = request("create", id="other", name="其他", kind="person", members=[])
        other = next(r for r in rows if r["id"] == "other")
        for directory in (root, Path(other["directory"])):
            with writer(directory) as owner:
                for chat in ("chat", "second", "archive", "images", "fail", "limits", "invalid"):
                    assert sdk.dc_add_chat(owner, chat.encode(), chat.encode(), bytes(work))
                    workspace(owner, "chats.update", id=chat, field="model", value="test")
                    workspace(owner, "chats.update", id=chat, field="draft", value=draft)
                workspace(owner, "chats.update", id="archive", field="archived", value=True)
        with writer() as owner:
            assert not call("attachment-list", "chat")["items"]
            assert not call("queue-list", "chat")["items"]
            assert not followups(owner)["items"]
            assert view("chat.followups.list", chat="chat") == followups(owner)
            denied = take(sdk.dc_read_view(bytes(root), wire(dict(
                op="chat.followups.enqueue", chat="chat", id=str(uuid4()), text="PRIVATE_FORBIDDEN"))))
            assert not denied["ok"] and not followups(owner)["items"]
            call("--stdin", "attachment-add", "chat", "clip.txt", code=69, stdin=body)
            call("--stdin", "queue-add", "chat", str(uuid4()), code=69, stdin=body)
        call("--stdin", "queue-add", "chat", str(uuid4()), code=69, stdin=body)
    with writer():
        call("--stdin", "attachment-add", "chat", "clip.txt", code=69, stdin=body)
    print("PASS read-only attachment and FIFO views alongside the GUI writer, both leases enforced")


def input_boundaries():
    uid = str(uuid4())
    # 共用入口会在进入模块前拒绝任务选项。逐字核对静态帮助，不能回显参数。
    help_text = subprocess.check_output([cli, "help"], cwd=work, timeout=10)
    assert b"attachment-list CHAT" in help_text and b"queue-edit CHAT" in help_text
    for opts in (("--session", "PRIVATE_SESSION"), ("--terminal-approval",), ("--model", "PRIVATE_MODEL")):
        result = subprocess.run(command((*opts, "queue-list", "chat")), cwd=work, input=b"",
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        assert result.returncode == 64 and result.stdout == b"" and result.stderr + b"\n" == help_text
    for opts in (("--revision", "1"), ("--stdin",), ("--config", "bad"),
                 ("--permissions", "request"), ("--approval-default", "no")):
        call(*opts, "queue-list", "chat", code=64)
    for args in (("attachment-list",), ("attachment-list", "chat", "extra"), ("queue-list", "../chat"),
                 ("attachment-invalid", "chat"), ("queue-invalid", "chat"), ("queue-add", "chat", uid),
                 ("--stdin", "attachment-add", "chat", "/absolute"), ("--stdin", "attachment-add", "chat", ".."),
                 ("--stdin", "attachment-add", "chat", "字" * 86), ("--stdin", "attachment-add", "chat", "a\nb"),
                 ("--stdin", "queue-add", "chat", "A" + uid[1:]), ("--stdin", "queue-add", "chat", "-" * 36),
                 ("--stdin", "queue-add", "chat", uid, "x" * 64), ("attachment-add", "chat", "relative"),
                 ("queue-edit", "chat", uid, "1", "1" * 64), ("--stdin", "queue-cancel", "chat", uid, "1", "1" * 64),
                 ("queue-cancel", "chat", uid, "1", "1" * 64), ("attachment-remove", "chat", "1" * 32, "2" * 64)):
        call(*args, code=64, stdin=b"yes\n")
    for invalid in ("-1", "", "0", "01", "1.0", "9223372036854775808"):
        call("--stdin", "queue-edit", "chat", uid, invalid, "a" * 64, code=64, stdin=body)
    for data_in in (b"", b"\t \r\n", b"x\0y", b"\xf0\x83", b"A" * 65537):
        call("--stdin", "attachment-add", "chat", "clip", stdin=data_in, code=64)
        call("--stdin", "queue-add", "chat", uid, stdin=data_in, code=64)
    for cmd in ("attachment-list", "queue-list"):
        call(cmd, "chat", code=64, identity=None)
        call(cmd, "chat", code=69, identity="other")
        call(cmd, "missing", code=1)
    for chat in ("missing", "archive"):
        call("--stdin", "attachment-add", chat, "clip", code=1, stdin=body)
        call("--stdin", "queue-add", chat, uid, code=1, stdin=body)
    assert not call("attachment-list", "chat")["items"] and not call("queue-list", "chat")["items"]
    print("PASS invalid options, IDs, snapshot, receipt, NUL, UTF-8, empty input, byte cap, archived or absent chats")


def input_identity_race():
    # 父进程故意不发 EOF，错误主体必须在尝试读入正文前退出。
    args = ("--stdin", "queue-add", "chat", str(uuid4()))
    with subprocess.Popen(command(args, "other"), cwd=work, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        try:
            assert proc.wait(timeout=8) == 69
        finally:
            if proc.poll() is None:
                proc.kill()
    read_fd, send_fd = os.pipe()
    try:
        os.write(send_fd, body)
        with subprocess.Popen(command(args), cwd=work, stdin=read_fd, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as proc:
            try:
                # 确定命令已读管道且在等待 EOF，再取得两份写锁并切走、切回同一 ID。
                remaining = array.array("i", [1])
                deadline = time.monotonic() + 10
                while remaining[0]:
                    fcntl.ioctl(read_fd, termios.FIONREAD, remaining)
                    assert time.monotonic() < deadline and proc.poll() is None
                    if remaining[0]:
                        time.sleep(.01)
                with identities() as request, writer():
                    rows = request("list")
                    rows = request("select", id="other", epoch=rows[0]["epoch"])
                    request("select", id="local", epoch=rows[0]["epoch"])
                os.close(send_fd)
                send_fd = None
                out, err = proc.communicate(timeout=12)
                check(args, 69, proc.returncode, out, err)
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(read_fd)
        if send_fd is not None:
            os.close(send_fd)
    assert not call("queue-list", "chat")["items"]
    print("PASS identity before input, no leases during input, epoch change back to the same identity rejected")


def chunk(tag, payload):
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))


def attachment_cases():
    text = body + b"\t" * (65536 - len(body))
    added = call("--stdin", "attachment-add", "chat", "原文.txt", stdin=text)
    single = added["singleID"]
    assert added["added"] == single and added["items"][0]["sha256"] == sha256(text).hexdigest()
    assert added["items"][0]["bytes"] == 65536
    call("--stdin", "attachment-add", "chat", "new.txt", code=1, stdin=body)
    assert view("attachments.read", chat="chat", draftID=single)["text"].encode() == text
    assert not call("attachment-list", "second")["items"]
    with identities() as request:
        rows = request("list")
        rows = request("select", id="other", epoch=rows[0]["epoch"])
        call("attachment-list", "chat", code=69)
        assert not call("attachment-list", "chat", identity="other")["items"]
        request("select", id="local", epoch=rows[0]["epoch"])
    selected = work / "data.bin"
    selected.write_bytes(b"\x00" + b"B" * (1048576 - 1))
    link = work / "link"
    link.symlink_to(selected)
    too_big = work / "oversized.txt"
    too_big.write_bytes(b"X" * 1048577)
    for path in (work, link, root / "conversations.sqlite", work / "absent", too_big):
        interactive("attachment-add", "chat", str(path), code=1)
    call("attachment-add", "chat", str(selected), stdin=b"y\n", code=64)
    interactive("attachment-add", "chat", str(selected), answer=b"no", code=1)
    changed = work / "changed.txt"
    changed.write_bytes(b"old")
    interactive("attachment-add", "chat", str(changed), answer=b"yes", code=1,
                callback=lambda: changed.write_bytes(b"new"))
    invalid = work / "bad.PNG"
    invalid.write_bytes(b"bad")
    interactive("attachment-add", "chat", str(invalid), answer=b"y", code=1)
    assert call("attachment-list", "chat")["items"] == added["items"]
    saved = interactive("attachment-add", "chat", str(selected), answer=b"y")
    assert [i["format"] for i in saved["items"]] == ["text", "file"]
    assert saved["items"][1]["bytes"] == 1048576 and saved["added"] == saved["items"][1]["id"]
    assert saved["items"][1]["sha256"] == sha256(selected.read_bytes()).hexdigest()
    interactive("attachment-remove", "chat", single, added["revision"], answer=b"yes", code=1)
    interactive("attachment-remove", "second", single, saved["revision"], answer=b"yes", code=1)
    interactive("attachment-remove", "chat", saved["added"], saved["revision"], answer=b"n", code=1)
    assert call("attachment-list", "chat")["items"] == saved["items"]
    removed = interactive("attachment-remove", "chat", saved["added"], saved["revision"], answer=b"yes")
    assert removed["removed"] == saved["added"] and removed["items"] == added["items"]
    empty = interactive("attachment-remove", "chat", single, removed["revision"], answer=b"yes")
    assert not empty["items"] and "singleID" not in empty
    assert view("chats.metadata", id="chat")["draft"] == draft
    print("PASS 64 KiB exact text and 1 MiB binary, restart, identity isolation, explicit selection, PNG, stale and declined removal")


def queue_cases():
    first, tail = str(uuid4()), str(uuid4())
    clip = call("--stdin", "attachment-add", "chat", "source.txt", stdin=body)
    start = call("--stdin", "queue-add", "chat", first, stdin=body)
    assert start["count"] == 1 and start["items"][0]["attachmentCount"] == 0
    assert start["items"][0]["version"] == sha256(body).hexdigest()
    assert call("--stdin", "queue-add", "chat", first, stdin=body) == start
    call("--stdin", "queue-add", "chat", first, stdin=b"different", code=1)
    assert call("attachment-list", "chat")["items"] == clip["items"]
    path = work / "context.txt"
    path.write_bytes(b"PRIVATE_FROZEN")
    both = interactive("attachment-add", "chat", str(path), answer=b"yes")
    call("--stdin", "queue-add", "chat", tail, clip["revision"], stdin=body, code=1)
    # 让单件转移的最后一步失败，核实多文件和消息在同一事务中一起回滚。
    with fixture_sql() as db:
        db.execute("CREATE TRIGGER owned_transfer_fault BEFORE INSERT ON chat_attachment_queue "
                   "WHEN NEW.chat LIKE 'followup:%' BEGIN SELECT RAISE(ABORT,'test fault');END")
        db.commit()
        call("--stdin", "queue-add", "chat", tail, both["revision"], stdin=body, code=1)
        assert call("attachment-list", "chat")["items"] == both["items"]
        assert call("queue-list", "chat")["items"] == start["items"]
        assert view("chats.metadata", id="chat")["draft"] == draft
        db.execute("DROP TRIGGER owned_transfer_fault")
        db.commit()
    queued = call("--stdin", "queue-add", "chat", tail, both["revision"], stdin=body)
    assert [item["id"] for item in queued["items"]] == [first, tail]
    row = queued["items"][1]
    assert row["attachmentCount"] == 2 and row["bytes"] == len(body)
    assert not call("attachment-list", "chat")["items"]
    call("--stdin", "queue-add", "chat", tail, both["revision"], stdin=body, code=1)
    call("--stdin", "queue-add", "chat", tail, stdin=body, code=1)
    with writer() as owner:
        assert call("queue-list", "chat")["items"] == queued["items"]
        assert not call("queue-list", "second")["items"]
        assert followups(owner)["head"] == {"id": first, "text": body.decode()}
        assert followups(owner)["items"][1]["text"].encode() == body
        call("--stdin", "queue-add", "chat", str(uuid4()), stdin=body, code=69)
    args = ("chat", tail, row["receipt"], row["version"])
    changed = b"PRIVATE_EDIT" + b"\t" * (65536 - len("PRIVATE_EDIT"))
    call("--stdin", "queue-edit", *args, stdin=changed + b"!", code=64)
    call("--stdin", "queue-edit", "second", *args[1:], stdin=changed, code=1)
    call("--stdin", "queue-edit", "chat", tail, "9223372036854775807", row["version"], stdin=changed, code=1)
    edited = call("--stdin", "queue-edit", *args, stdin=changed)
    assert edited["items"][0] == start["items"][0]
    current = edited["items"][1]
    assert current == dict(row, version=sha256(changed).hexdigest(), bytes=65536)
    call("--stdin", "queue-edit", *args, stdin=b"stale", code=1)
    interactive("queue-cancel", *args, answer=b"yes", code=1)
    cancel = ("queue-cancel", "chat", tail, current["receipt"], current["version"])
    interactive(*cancel, answer=b"no", code=1)
    with writer() as owner:
        assert followups(owner)["items"][1]["text"].encode() == changed
    assert call("queue-list", "chat")["items"] == edited["items"]
    cancelled = interactive(*cancel, answer=b"yes")
    assert cancelled["withdrawn"] == tail and cancelled["items"] == start["items"]
    assert not call("attachment-list", "chat")["items"]
    with fixture_sql() as db:
        assert db.execute("SELECT withdrawn,canonical_seq,body FROM chat_followups WHERE id=?", (tail,)).fetchone() == (1, -1, None)
        assert not db.execute("SELECT id FROM chat_attachment_queue WHERE chat=?", ("followup:chat:" + tail,)).fetchall()
        assert not db.execute("SELECT id FROM attachment_drafts WHERE id IN (?,?)", (clip["singleID"], both["added"])).fetchall()
    # 撤回后以同一 UUID 和原文重试，服务可能确认旧请求，CLI 不得误报新入队。
    second = str(uuid4())
    pending = call("--stdin", "queue-add", "chat", second, stdin=body)["items"][-1]
    interactive("queue-cancel", "chat", second, pending["receipt"], pending["version"], answer=b"yes")
    call("--stdin", "queue-add", "chat", second, stdin=body, code=1)
    assert call("queue-list", "chat")["items"] == start["items"]
    assert view("chats.metadata", id="chat")["draft"] == draft
    print("PASS FIFO, UUID deduplication, frozen selection, rollback on failed move, exact edit and withdrawal, no requeue")


def image_cases():
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(b"\0\x17\x2a\x63\xff")) + chunk(b"IEND", b""))
    path = work / "photo.dat"
    path.write_bytes(png)
    image = interactive("attachment-add", "images", str(path), answer=b"yes")
    assert image["items"][0]["format"] == "png" and image["items"][0]["width"] == 1
    args = ("queue-add", "images", str(uuid4()), image["revision"])
    call("--stdin", *args, stdin=b"yes\n", code=1)
    call(*args, stdin=b"yes\n", code=64)
    interactive(*args, answer=b"n", code=1)
    assert not call("queue-list", "images")["items"]
    assert call("attachment-list", "images")["items"] == image["items"]
    queued = interactive(*args, answer=b"yes")
    row = queued["items"][0]
    assert row["attachmentCount"] == 1 and not call("attachment-list", "images")["items"]
    edited = call("--stdin", "queue-edit", "images", row["id"], row["receipt"], row["version"], stdin=body)
    assert edited["items"][0]["attachmentCount"] == 1
    assert edited["items"][0]["version"] == sha256(body).hexdigest()
    print("PASS PNG detected by bytes, no piped image consent, local confirmation and caption edit retain the image")


def stale_queue():
    uid = str(uuid4())
    original = call("--stdin", "queue-add", "second", uid, stdin=draft.encode())["items"][0]
    assert view("chats.metadata", id="second")["draft"] == ""

    def edit_during_confirmation():
        with writer() as owner:
            followups(owner, "edit", chat="second", id=uid, receipt=original["receipt"],
                      version=original["version"], text="PRIVATE_GUI_EDIT")

    interactive("queue-cancel", "second", uid, original["receipt"], original["version"],
                answer=b"yes", code=1, callback=edit_during_confirmation)
    current = call("queue-list", "second")["items"][0]
    assert current["version"] == sha256(b"PRIVATE_GUI_EDIT").hexdigest()
    assert current["receipt"] == original["receipt"]
    retry = call("--stdin", "queue-add", "second", uid, stdin=draft.encode())
    assert retry["items"] == [current]
    interactive("queue-cancel", "second", uid, current["receipt"], current["version"], answer=b"yes")
    assert not call("queue-list", "second")["items"]
    # 只在独立的故障会话改变内容，保留原版本值，检测能否识别二者不一致。
    damaged = call("--stdin", "queue-add", "invalid", str(uuid4()), stdin=body)["items"][0]
    with fixture_sql() as db:
        db.execute("UPDATE chat_followups SET body='PRIVATE_CORRUPT' WHERE chat='invalid'")
        db.commit()
        call("queue-list", "invalid", code=1)
        call("--stdin", "queue-edit", "invalid", damaged["id"], damaged["receipt"], damaged["version"],
             stdin=b"cannot replace", code=1)
        assert db.execute("SELECT body FROM chat_followups WHERE chat='invalid'").fetchall() == [("PRIVATE_CORRUPT",)]
    print("PASS only equal draft cleared, GUI edit during confirmation retained on stale cancel and original retry, damaged queue refused")


def limits():
    with writer() as owner:
        path = work / "limit.txt"
        path.write_text("PRIVATE_LIMIT")
        for _ in range(64):
            workspace(owner, "attachments.queueFile", chat="limits", path=str(path), format="file")
        for _ in range(256):
            followups(owner, "enqueue", chat="limits", id=str(uuid4()), text="PRIVATE_LIMIT")
    assert call("queue-list", "limits")["count"] == 256
    interactive("attachment-add", "limits", str(path), answer=b"yes", code=1)
    batch = call("--stdin", "attachment-add", "limits", "single", stdin=body)
    assert batch["count"] == 65 and batch["singleID"] == batch["items"][0]["id"]
    call("--stdin", "queue-add", "limits", str(uuid4()), batch["revision"], stdin=body, code=1)
    assert call("attachment-list", "limits")["items"] == batch["items"]
    assert call("queue-list", "limits")["count"] == 256
    print("PASS 64 queued files plus single, 256 pending messages, overflow retained exact selection")


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        if self.server.fail:
            raw = wire(dict(error=dict(message="PRIVATE_FAILURE")))
            self.send_response(400)
        else:
            message = dict(role="assistant", content="Local receipt.")
            raw = wire(dict(choices=[dict(message=message, finish_reason="stop")]))
            self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def send(owner, chat, item, settings):
    worker = sdk.dc_open_chat_worker(owner, chat.encode())
    assert worker
    committed = I()
    try:
        result = take(sdk.dc_run_chat_followup(
            worker, chat.encode(), b"test", item["id"].encode(), wire(settings),
            item["text"].encode(), None, b"", C.byref(committed), None, None, None))
        return result["status"], committed.value
    finally:
        sdk.dc_close(worker)


def delivery(peer):
    settings = dict(base_url="http://127.0.0.1:{}/v1".format(peer.server_port), model="test", protocol="chat",
                    stream=False, desktop_auth="none", desktop_tools="noTools")
    frozen = call("--stdin", "attachment-add", "chat", "frozen.txt", stdin=b"PRIVATE_SELECTED")
    caption = b"PRIVATE_CAPTION"
    current = call("--stdin", "queue-add", "chat", str(uuid4()), frozen["revision"], stdin=caption)
    assert current["count"] == 2
    later = call("--stdin", "attachment-add", "chat", "later.txt", stdin=b"PRIVATE_LATER")
    with writer() as owner:
        first, tail = followups(owner)["items"]
        assert send(owner, "chat", tail, settings) == ("busy", 0)
        assert send(owner, "chat", dict(first, text="wrong"), settings) == ("busy", 0)
        assert not peer.requests
        assert send(owner, "chat", first, settings) == ("completed", 1)
        assert send(owner, "chat", first, settings) == ("busy", 0)
        assert len(peer.requests) == 1 and b"PRIVATE_SELECTED" not in wire(peer.requests[0])
        assert call("queue-list", "chat")["items"] == [current["items"][1]]
    with writer() as owner:
        assert send(owner, "chat", tail, settings) == ("completed", 1)
        assert not followups(owner)["items"]
        assert len(peer.requests) == 2
        messages = take(sdk.dc_messages(owner, b"chat"))
        assert [r["attachment"]["id"] for r in messages if "attachment" in r] == [frozen["singleID"]]
    assert b"PRIVATE_SELECTED" in wire(peer.requests[1]) and caption in wire(peer.requests[1])
    assert all(marker not in wire(peer.requests) for marker in (b"PRIVATE_DRAFT", b"PRIVATE_LATER", bytes(base)))
    call("--stdin", "queue-add", "chat", first["id"], stdin=body, code=1)
    call("--stdin", "queue-edit", "chat", first["id"], first["receipt"], first["version"], stdin=body, code=1)
    interactive("queue-cancel", "chat", first["id"], first["receipt"], first["version"], answer=b"yes", code=1)
    assert not call("queue-list", "chat")["items"]
    assert call("attachment-list", "chat")["items"] == later["items"]
    assert view("chats.metadata", id="chat")["draft"] == draft
    print("PASS SDK consumes only exact CLI queue head across restarts, frozen input sent once, unrelated draft and attachment retained")
    with writer() as owner:
        image = followups(owner, chat="images")["head"]
        assert send(owner, "images", image, settings) == ("busy", 0)
        assert len(peer.requests) == 2 and followups(owner, chat="images")["head"] == image
        vision = dict(settings, desktop_input_modalities=["text", "image"])
        assert send(owner, "images", image, vision) == ("completed", 1)
        assert b"data:image/png;base64," in wire(peer.requests[-1])
        assert not followups(owner, chat="images")["items"]
    print("PASS non-vision route blocks image with no request, explicit image route and prior local confirmation allow delivery")
    peer.fail = True
    uid = str(uuid4())
    call("--stdin", "queue-add", "fail", uid, stdin=body)
    with writer() as owner:
        item = followups(owner, chat="fail")["head"]
        status, committed = send(owner, "fail", item, settings)
        assert committed == 1 and status != "completed" and len(peer.requests) == 4, (status, committed, len(peer.requests))
    assert not call("queue-list", "fail")["items"]
    call("--stdin", "queue-add", "fail", uid, stdin=body, code=1)
    with writer() as owner:
        assert send(owner, "fail", item, settings) == ("busy", 0)
        assert not followups(owner, chat="fail")["items"] and len(peer.requests) == 4
        history = take(sdk.dc_messages(owner, b"fail"))
        assert [r["content"] for r in history if r["role"] == "user"] == [body.decode()]
    print("PASS HTTP 400 after durable append, one user message, one failed request, no replay on cold retry or SDK redelivery")
    # 用真正的模型切换把独立会话限制为仅文字，即使具备视觉能力也不能送走待发图片。
    selected = interactive("attachment-add", "second", str(work / "photo.dat"), answer=b"yes")
    with writer() as owner:
        profile = dict(id="test", model="test", name="Local fixture", endpoint=settings["base_url"],
                       protocolName="chat", maxOutput=256, inputModalities=["text", "image"])
        config = workspace(owner, "config.save", revision=0, models=[profile], providers=[])
        plan = workspace(owner, "chats.model.preview", chat="second", target="test", revision=config["revision"],
                         imagePolicy="textOnly")
        assert plan["canSwitch"] and plan["imagePolicy"] == "textOnly"
        fields = {k: plan[k] for k in ("currentID", "historyHash", "pendingID", "currentImagePolicy", "imagePolicy")}
        workspace(owner, "chats.model.apply", chat="second", target="test", revision=config["revision"], **fields)
    frozen = interactive("queue-add", "second", str(uuid4()), selected["revision"], answer=b"yes")
    with writer() as owner:
        item = followups(owner, chat="second")["head"]
        assert send(owner, "second", item, vision) == ("busy", 0)
        assert len(peer.requests) == 4 and followups(owner, chat="second")["head"] == item
    assert call("queue-list", "second")["items"] == frozen["items"]
    print("PASS per-chat text-only policy blocks even an image-capable model and confirmed selection before network I/O")


with tempfile.TemporaryDirectory(prefix="cli-attachments-") as temp:
    base = Path(temp).resolve()
    root, work, home, tmp = (base / part for part in ("state", "work", "home", "tmp"))
    for directory in (root, work, home, tmp):
        directory.mkdir(mode=0o700)
    os.environ.update(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(tmp),
                      XDG_CONFIG_HOME=str(home), XDG_DATA_HOME=str(home), XDG_CACHE_HOME=str(home),
                      XDG_STATE_HOME=str(home), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    sdk = sdk_open()
    prepare()
    input_boundaries()
    input_identity_race()
    attachment_cases()
    queue_cases()
    image_cases()
    stale_queue()
    limits()
    with HTTPServer(("127.0.0.1", 0), Peer) as server:
        server.requests = []
        server.fail = False
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            delivery(server)
        finally:
            server.shutdown()
            thread.join(10)
            assert not thread.is_alive()
