"""固定回环响应验证真实桌面读写、硬拒绝与授权审计，人工回调一律拒绝。"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading


lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_chats", [P], P),
    ("dc_workspace_request", [P, S], P), ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run", [P, S, S, S, P], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result

Approve = C.CFUNCTYPE(C.c_int, P, S, S)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", P), ("approve", Approve), ("cancel", P)]


prompts = []


@Approve
def refuse(_, name, args):
    prompts.append((name.decode(), json.loads(args)))
    return 0


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


def wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        last = request["messages"][-1]
        self.server.events.append(last)
        if last["role"] == "tool":
            message = dict(role="assistant", content="FIXTURE_FINISHED")
        else:
            name, args = self.server.action
            fn = dict(name=name, arguments=json.dumps(args, ensure_ascii=False))
            message = dict(role="assistant", tool_calls=[dict(id="owned-call", type="function", function=fn)])
        answer = wire(dict(choices=[dict(message=message, finish_reason="tool_calls" if "tool_calls" in message else "stop")]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(answer)))
        self.end_headers()
        self.wfile.write(answer)


def exercise(root, peer):
    work, state, project = root / "work", root / "state", root / "project"
    for folder in (work, state, work / ".git", project, project / "src"):
        folder.mkdir(mode=0o700)
    (work / "note.txt").write_text("READ_FIXTURE")
    (work / ".env").write_text("PRIVATE_FIXTURE")
    (work / "link").symlink_to(work / "note.txt")
    store = lib.dc_open(os.fsencode(state))
    assert store
    hooks = Hooks(None, None, refuse, None)
    # 本套件核对旧文件工具的审批/审计兼容性，显式使用 DSH legacy 配置保留这些入口。
    settings = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="chat",
                    model="fixture", desktop_tools="ask", desktop_file_profile="dsh-rc3",
                    stream=False, max_rounds=4)

    def turn(mode, label, tool, args, expected, count, *, folder=work, terminal=False):
        chat = mode + "-" + label
        assert lib.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(folder))
        if folder == project:
            row, = [item for item in take(lib.dc_chats(store)) if item["id"] == chat]
            assert row["project"] == "fixture"
        choice = take(lib.dc_workspace_request(store, wire(dict(op="permissions.set", chat=chat, mode=mode))))
        assert choice["ok"] and choice["data"]["mode"] == mode
        prompts.clear()
        peer.action, peer.events = (tool, args), []
        config = wire(dict(settings, desktop_terminal_review=terminal))
        result = take(lib.dc_run(store, chat.encode(), config, b"Verify fixture", C.byref(hooks)))
        receipts = [m for m in peer.events if m["role"] == "tool"]
        print(chat, result, "manual", len(prompts), "tools", receipts, flush=True)
        assert prompts == [(tool, args)] * count
        if expected:
            assert result["status"] == expected, result
        return receipts

    try:
        answer = take(lib.dc_workspace_request(store, wire(dict(
            op="projects.create", id="fixture", name="Fixture", path=str(project),
            instructions="", model="", policy="ask", context=[]))))
        assert answer["ok"], answer
        for mode in ("request", "agent", "full-access"):
            seen = turn(mode, "read", "read_file", dict(path="note.txt"), "completed", 0)
            assert len(seen) == 1 and "READ_FIXTURE" in seen[0]["content"]
            path = mode + "-safe.txt"
            ask = mode == "request"
            turn(mode, "write", "write_file", dict(path=path, text="WRITTEN", expected_sha256="new"),
                 "denied" if ask else "completed", int(ask))
            if ask:
                assert not (work / path).exists()
            else:
                assert (work / path).read_text() == "WRITTEN"
            # 已登记项目和普通绑定目录分别经过宿主权限判断。旧版本冲突不得覆盖磁盘。
            target = "src/" + path
            (project / target).write_text("before")
            args = dict(path=target, old_text="before", new_text="after",
                        expected_sha256=hashlib.sha256(b"before").hexdigest())
            turn(mode, "patch", "patch_file", args, "denied" if ask else "completed", int(ask), folder=project)
            assert (project / target).read_text() == ("before" if ask else "after")
            if not ask:
                seen = turn(mode, "stale", "write_file", dict(path=target, text="NO",
                            expected_sha256=args["expected_sha256"]), "completed", 0, folder=project)
                receipt = json.loads(seen[0]["content"])
                assert len(seen) == 1 and receipt["error"] == "file_version_conflict"
                assert receipt["reason"] == "digest_mismatch" and receipt["effectApplied"] is False
                assert (project / target).read_text() == "after"
                turn(mode, "terminal", "write_file", dict(path="refused.txt", text="NO", expected_sha256="new"),
                     "denied", 1, folder=project, terminal=True)
                assert not (project / "refused.txt").exists()
            if sys.platform.startswith("linux"):
                for i, target in enumerate((".git/config", ".env", "link")):
                    turn(mode, f"sensitive-{i}", "write_file", dict(path=target, text="NO", expected_sha256="new"),
                         "denied", 1)
                # 与旧套件使用同一条无副作用的字面测试。这里独立检查工具回执，旧套件另核对整轮终态。
                feedback = turn(mode, "system-deny", "shell", dict(command="printf '%s' rm /"), None, 0)
                assert len(feedback) == 1 and feedback[0]["tool_call_id"] == "owned-call"
                assert feedback[0]["content"].startswith("Tool not executed. Forbidden: destructive system operation.")
        assert not (work / ".git/config").exists()
        assert (work / ".env").read_text() == "PRIVATE_FIXTURE"
        assert (work / "note.txt").read_text() == "READ_FIXTURE" and (work / "link").is_symlink()
        lib.dc_close(store)
        store = lib.dc_open(os.fsencode(state))
        assert store
        for mode in ("request", "agent", "full-access"):
            chat = mode + "-patch"
            answer = take(lib.dc_workspace_request(store, wire(dict(op="permissions.get", chat=chat))))
            assert answer["ok"] and answer["data"]["mode"] == mode
    finally:
        lib.dc_close(store)
    # 宿主关闭后才用独立 SQLite 实例读取，不竞争运行中数据库的文件锁。
    with sqlite3.connect(str(state / "conversations.sqlite")) as db:
        rows = db.execute("SELECT g.chat,g.tool,g.status,g.allowed,r.via,r.rule FROM grant_records g "
                          "LEFT JOIN grant_risk_v2 r ON g.id=r.grant_id WHERE g.allowed=1 ORDER BY g.chat").fetchall()
        print("approved", rows, flush=True)
        if sys.platform.startswith("linux"):
            assert rows == [(mode+"-"+label, tool, "expired", 1, "host_policy", "workspace-nofollow-parent")
                            for mode in ("agent", "full-access")
                            for label, tool in (("patch", "patch_file"), ("stale", "write_file"), ("write", "write_file"))]
            assert db.execute("SELECT count(*) FROM grant_records WHERE chat LIKE '%-system-deny'").fetchone() == (0,)
            records = db.execute("SELECT name,stage FROM tool_records WHERE chat LIKE '%-system-deny'").fetchall()
            assert records == [("shell", "not_executed")] * 3, records


with tempfile.TemporaryDirectory(prefix="bound-stage-") as directory, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        exercise(Path(directory).resolve(), server)
    finally:
        server.shutdown()
        thread.join()
print("PASS", sys.platform, "direct workspace fixture")
