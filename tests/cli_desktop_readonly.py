"""只用隔离的桌面 C 仓和本机任务服务，查询不能提交任务、获得审批或写入会话。"""
from contextlib import closing, contextmanager
import ctypes as C
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time

from cli_desktop_controls import I, P, S, cli, data, encode, invoke, prepare, sdk, take
from desktop_fixture_sqlite import connect

sdk.dc_native_service_progress.argtypes = [P, S, S]
sdk.dc_native_service_progress.restype = I
sdk.dc_native_service_finish_with_diagnostic.argtypes = [P, S, S, S, C.c_size_t, I, S]
sdk.dc_native_service_finish_with_diagnostic.restype = I
sdk.dc_native_service_review_begin.argtypes = [P, S, S, S, C.c_uint]
sdk.dc_native_service_review_begin.restype = I
sdk.dc_native_service_review_poll.argtypes = [P, S, I]
sdk.dc_native_service_review_poll.restype = I


@contextmanager
def desktop(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        yield root, catalog, request
        assert request("config.list") == saved
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def empty_view(identity, op):
    expected = dict(identity=identity, chat="first")
    if op == "goal":
        expected["goal"] = None
    else:
        expected.update({op: [], "has_more": False})
        if op != "schedules":
            expected["next_before"] = 0
    return expected


def empty(base, op):
    with desktop(base) as (root, _, request):
        result = invoke(root, "--identity", "local", op, "first")
        assert result == empty_view("local", op), result
        invoke(root, op, "missing", code=1)
        invoke(root, "--identity", "other", op, "first", code=69)
        invoke(root, op, "", code=64)
        print("PASS", op, "empty view, missing chat and wrong identity while both leases held")


def absent(base):
    with desktop(base) as (root, _, request):
        invoke(root, "wait", "task_missing", "1", code=69)
        assert not (root / "command-server.json").exists()
        print("PASS wait does not start an owner")


def locked(base):
    # 身份快照自身的 SQLite 忙等待长于一秒。只锁住本夹具，验证总期限也覆盖第一次身份查询。
    with desktop(base) as (root, _, request):
        pass
    assert invoke(root, "goal", "first") == empty_view("local", "goal")
    # 不切换 SQLite 的日志或锁定模式，关闭这个文件描述符即可释放临时锁。
    with (root / "identities.sqlite").open("r+b") as handle:
        fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        started = time.monotonic()
        result = invoke(root, "--identity", "local", "wait", "task_locked", "1", code=124)
        elapsed = time.monotonic() - started
        assert .85 <= elapsed < 2.8 and result == dict(ok=False, data=dict(error="wait_timeout"))
    assert invoke(root, "goal", "first") == empty_view("local", "goal")
    print("PASS wait 1s includes a blocked identity snapshot, elapsed %.3fs, identity still readable" % elapsed)


def select_other(catalog):
    rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="Other",
                                                            kind="person", members=[]))))
    other = next(row for row in rows if row["id"] == "other")
    data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=other["epoch"]))))
    return other["directory"]


def same_chat(root, catalog, operations):
    # 两个身份都持有写租约，同名聊天必须只读到后选中的那一份。
    second = sdk.dc_open(os.fsencode(select_other(catalog)))
    assert second
    try:
        assert sdk.dc_add_chat(second, b"first", b"other", b"")
        for op in operations:
            assert invoke(root, op, "first") == empty_view("other", op)
            invoke(root, "--identity", "local", op, "first", code=69)
    finally:
        sdk.dc_close(second)


def audit(base):
    # 人工放入已结算及待核对的记录，保留真实 C 只读查询。无需授予权限或执行文件操作。
    with desktop(base) as (root, catalog, request), closing(connect(root / "conversations.sqlite")) as db:
        start = 2**40
        secret = "private-write"
        effects = {50: "unknown", 49: "failed", 48: "prepared"}
        decisions = {50: "denied", 49: "awaiting", 48: "issued_once", 47: "interrupted"}
        with db:
            for chat, offset, count in (("first", start, 51), ("second", start + 100, 50)):
                db.executemany("INSERT INTO grant_records(id,chat,tool,args,args_hash,allowed,status,started) "
                               "VALUES(?,?,?,?,?,?,?,123)",
                               [(offset+i, chat, secret, secret, secret, i not in (50, 49, 47), decisions.get(i, "expired"))
                                for i in range(count)])
                db.executemany("INSERT INTO file_operations(rowid,id,chat,run,call_id,proposal,grant_id,project,root,"
                               "device,inode,path,operation,before_hash,after_hash,existed,after_exists,args_hash,state,"
                               "detail,created) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,123)",
                               [(offset+i, format(offset+i, "064x"), chat, secret, secret, offset+i,
                                 0 if i in (50, 49, 47) else offset+i,
                                 secret, secret, "1", "2", secret, "write", secret, secret, 0, 1, secret,
                                 effects.get(i, "applied"), secret) for i in range(count)])
            db.execute("INSERT INTO grant_decision_audit VALUES(?,'manual',123,?)", (start, secret))
            db.execute("INSERT INTO grant_decision_audit VALUES(?,'turn_class',123,?)", (start+3, secret))
            if sys.platform == "darwin":
                # 单独构造已保存的宿主审计。夹具不运行审批流程、模型或工作区工具。
                db.execute("CREATE TABLE IF NOT EXISTS grant_risk_v2(grant_id INTEGER PRIMARY KEY,risk TEXT,"
                           "rule TEXT,via TEXT,model TEXT,decision TEXT,reason TEXT,downgraded INTEGER,at INTEGER)")
                db.executemany("INSERT INTO grant_risk_v2 VALUES(?,?,?,?,?,'allow',?,0,123000)",
                               [(start+i, secret, secret, via, secret, secret)
                                for i, via in enumerate(("host_policy", "model_review"), 1)])
            db.execute("INSERT INTO tool_records(id,chat,run,proposal,call_id,name,arguments,result,stage,outcome,"
                       "grant_id,created) VALUES(7,'first',?,1,?,?,?,?, 'committed','completed',?,123)",
                       (secret, secret, secret, secret, secret, start))
        version = db.execute("PRAGMA data_version").fetchone()
        for op, key in (("receipts", "cursor"), ("grants", "id")):
            head = invoke(root, op, "first")
            assert set(head) == {"identity", "chat", op, "has_more", "next_before"}
            assert head["identity"] == "local" and head["chat"] == "first"
            assert head["has_more"] is True and head["next_before"] == start + 1
            tail = invoke(root, op, "first", str(head["next_before"]))
            assert tail["has_more"] is False and tail["next_before"] == start
            rows = head[op] + tail[op]
            assert [r[key] for r in rows] == list(range(start + 50, start - 1, -1))
            if op == "receipts":
                assert all(set(r) == {"cursor", "grant", "revision", "state", "created", "finished"} for r in rows)
                assert [r["state"] for r in rows[:4]] == ["unknown", "failed", "prepared", "applied"]
                assert [r["grant"] for r in rows[:4]] == [0, 0, start+48, 0]
                assert all(r["grant"] == r[key] and r["state"] == "applied" for r in rows[4:])
            else:
                assert rows[0] == dict(id=start + 50, started=123, decided=0, ended=0, waitMs=0, allowed=False,
                                       status="denied", originKind="unrecorded", executionStatus="unrecorded")
                assert rows[-1] == dict(id=start, started=123, decided=0, ended=0, waitMs=0, allowed=True,
                                        status="expired", via="manual", originKind="unrecorded",
                                        executionStatus="completed", recordID=7)
                assert rows[-4]["via"] == "turn_class"
                assert [r["status"] for r in rows[1:4]] == ["awaiting", "issued_once", "interrupted"]
                if sys.platform == "darwin":
                    assert (rows[-2]["via"], rows[-3]["via"]) == ("host_policy", "model_review")
                assert all(set(row) <= set(rows[-1]) for row in rows)
            other = invoke(root, op, "second")
            assert len(other[op]) == 50 and other["has_more"] is False and other["next_before"] == start + 100
            assert invoke(root, op, "first", str(start))[op] == []
        assert db.execute("PRAGMA data_version").fetchone() == version
        # 拒绝把受损的状态字段当作正常文本输出。
        with db:
            db.execute("UPDATE file_operations SET state=? WHERE rowid=?", (secret, start + 50))
            db.execute("UPDATE grant_records SET status=? WHERE id=?", (secret, start + 50))
        for op in ("receipts", "grants"):
            invoke(root, op, "first", code=1)
        same_chat(root, catalog, ("receipts", "grants"))
        print("PASS receipt and grant pages 50+1 and 50, 64-bit IDs, sources, privacy, malformed rows, chat and identity")


def plans(base):
    with desktop(base) as (root, catalog, request):
        goal = request("goal.create", chat="first", objective="private-write", maxGoalRounds=9)
        for action in ("active", "pause", "resume", "blocked", "complete"):
            if action != "active":
                extra = dict(blockedReason=dict(code="private-draft", message="private-write")) if action == "blocked" else {}
                goal = request("goal." + action, chat="first", id=goal["id"], revision=goal["revision"], **extra)
            fields = ("phase", "revision", "maxGoalRounds", "roundsStarted", "createdAt", "updatedAt")
            assert invoke(root, "goal", "first") == dict(identity="local", chat="first", goal={k: goal[k] for k in fields})
            assert request("goal.get", chat="first") == goal
        assert invoke(root, "goal", "second")["goal"] is None
        for op in ("goal", "schedules"):
            invoke(root, op, "third", code=1)

        target = int(time.time() + 86400) * 1000
        records = [request("schedule.create", chat="first", title="private-draft", prompt="private-write",
                           timing=dict(kind="at", utcMs=target)) for _ in range(65)]
        records.sort(key=lambda row: row["id"])
        with closing(connect(root / "conversations.sqlite")) as db:
            version = db.execute("PRAGMA data_version").fetchone()
            first = invoke(root, "schedules", "first")
            cursor = dict(targetMs=target, id=records[63]["id"])
            assert first["has_more"] is True and first["next"] == cursor
            last = invoke(root, "schedules", "first", str(target), cursor["id"])
            assert last["has_more"] is False and "next" not in last
            assert first["schedules"] + last["schedules"] == [
                dict(id=r["id"], revision=r["revision"], targetMs=target, state="active", kind="at") for r in records]
            assert invoke(root, "schedules", "second")["schedules"] == []
            assert db.execute("PRAGMA data_version").fetchone() == version
        # 旧页末行时间发生变化时，使用原二元游标仍可读到下一行，不按行号跳过它。
        moved = request("schedule.update", chat="first", id=cursor["id"], revision=records[63]["revision"],
                        targetMs=target, timing=dict(kind="at", utcMs=target + 60000))
        remaining = invoke(root, "schedules", "first", str(target), cursor["id"])
        assert [(r["id"], r["targetMs"]) for r in remaining["schedules"]] == [
            (records[-1]["id"], target), (moved["id"], target+60000)]
        assert not (root / "command-server.json").exists()
        same_chat(root, catalog, ("goal", "schedules"))
        print("PASS private goal phases, 64+1 tied reminders, selected identity, no write or dispatch")


def invalid(base):
    with desktop(base) as (root, _, request):
        for op in ("receipts", "grants", "goal", "schedules", "wait"):
            invoke(root, op, code=64)
            invoke(root, "--stdin", op, "first", code=64)
            invoke(root, "--revision", "1", op, "first", code=64)
            invoke(root, "--terminal-approval", op, "first", code=64)
        for op in ("receipts", "grants", "wait"):
            for n in ("0", "-1", "+1", "1.5", "9223372036854775808"):
                invoke(root, op, "first", n, code=64)
        for args in (("schedules", "first", "1"), ("schedules", "first", "2", "../bad"),
                     ("schedules", "first", "-1", "id"), ("goal", "first", "edit"),
                     ("receipts", "first", "1", "2"), ("wait", "task", "3601"), ("wait", "task", "1", "2"),
                     ("wait", ""), ("wait", "a" * 129), ("wait", "t/w"), ("wait", "t\n")):
            invoke(root, *args, code=64)
        assert not (root / "command-server.json").exists()
        print("PASS invalid cursor, chat, flags, durations and arities refused")


def waiting(base):
    with desktop(base) as (root, _, request):
        service = sdk.dc_native_service_open_modes(os.fsencode(root), 0, 1)
        assert service
        public = dict(providers=[dict(id="p", name="Provider", routeID="route")],
                      models=[dict(id="m0", name="Demo", model="wire-0", providerID="p")], projects=[])

        def start(label):
            # 夹具仅创建真实的本机任务记录，由测试宿主取走，不调用模型和工具。
            task = invoke(root, "start", "route", "wire-0", label, "private-draft")["data"]["id"]
            assert take(sdk.dc_native_service_take(service))["id"] == task
            assert sdk.dc_native_service_bind(service, task.encode(), b"first", b"m0", b"")
            return task

        def finish(task, state):
            payload = ("🍃" * (4200 if state == "completed" else 1) + "fixture-result").encode()
            assert sdk.dc_native_service_finish(service, task.encode(), state.encode(), payload, len(payload), 0)

        def check(task, state):
            status = invoke(root, "status", task)["data"]
            assert status["state"] == state and not status["cancel_requested"]
            if state == "completed":
                assert status["text"] == "🍃" * 4096 and status["has_more"]
            keys = ("id", "chat_id", "state", "cancel_requested", "effects_may_have_occurred", "native_recovery_required")
            assert status["chat_id"] == "first"
            actual = invoke(root, "--identity", "local", "wait", task)
            assert actual == dict(ok=True, data={key: status[key] for key in keys}), actual
            assert invoke(root, "status", task)["data"] == status
            assert not sdk.dc_native_service_take(service)

        try:
            assert sdk.dc_native_service_catalog(service, encode(public), 1)
            assert invoke(root, "wait", "task_missing", code=1) == dict(ok=False, data=dict(error="native_task_not_found"))
            task = start("stall")
            started = time.monotonic()
            timeout = invoke(root, "wait", task, "1", code=124)
            assert .85 <= time.monotonic() - started < 3 and timeout == dict(ok=False, data=dict(error="wait_timeout"))
            assert invoke(root, "status", task)["data"]["state"] == "running"
            assert sdk.dc_native_service_progress(service, task.encode(), b"waiting_approval")
            check(task, "waiting_approval")
            finish(task, "failed")
            check(task, "failed")
            for phase in ("completed", "cancelled", "unknown", "waiting_budget"):
                task = start(phase)
                finish(task, phase)
                check(task, phase)
            # 同一聊天可有多个任务，诊断严格绑定到本次失败。等候摘要不带轨迹或错误正文。
            observed = dict(status="failed", transportObserved=True, lastHttpStatus=429, approvalObserved=True)
            window = dict(measure="heuristic-token-estimate", minimumWindow=12004,
                          selectedWindow=8192, maximumWindow=65536, canRaiseWithinLimits=True)
            small = dict(status="budget", transportObserved=False, approvalObserved=False, context=window)
            saved = []
            invalid = (dict(observed, text="forbidden"), dict(observed, status="failed\0extra"),
                       dict(observed, lastHttpStatus=99), dict(observed, approvalObserved=1),
                       dict(observed, transportObserved=False), dict(small, context=dict(window, raw="excluded")),
                       dict(small, context=dict(window, selectedWindow=-1)), dict(small, status="busy"),
                       dict(small, context=dict(window, measure="invalid")), {"extra": "!" * 1024})
            for n, facts in enumerate((observed, small) + invalid):
                task = start("evidence-%d" % n)
                assert sdk.dc_native_service_finish_with_diagnostic(service, task.encode(), b"failed",
                                                                   b"checked", 7, 0, encode(facts))
                visible = invoke(root, "status", task)["data"]
                assert visible["state"] == "failed" and visible["text"] == "checked"
                if n < 2:
                    assert visible["diagnostic"] == facts
                    check(task, "failed")
                else:
                    assert "diagnostic" not in visible
                saved.append((task, visible))
            task = start("restart")
            sdk.dc_native_service_close(service)
            service = sdk.dc_native_service_open_modes(os.fsencode(root), 0, 1)
            assert service and sdk.dc_native_service_catalog(service, encode(public), 1)
            check(task, "interrupted")
            for previous, expected in saved:
                assert invoke(root, "status", previous)["data"] == expected
            assert not sdk.dc_native_service_take(service)
            print("PASS per-task failure observations, invalid or unrelated facts omitted, durable restart")
            print("PASS wait timeout, approval, budget, long UTF-8, all terminal states, no cancellation or replay")
        finally:
            if service:
                sdk.dc_native_service_close(service)


def scope(base):
    # 只由本地测试宿主提供固定提案。检查终端中权限文字和拒绝路径，不派发模型或工具。
    with desktop(base) as (root, _, request):
        service = sdk.dc_native_service_open_modes(os.fsencode(root), 0, 1)
        assert service
        public = dict(providers=[dict(id="p", name="Provider", routeID="route")],
                      models=[dict(id="m0", name="Demo", model="wire-0", providerID="p")], projects=[])
        try:
            assert sdk.dc_native_service_catalog(service, encode(public), 1)
            for n, (tool, action, kind) in enumerate([
                ("temporary_path_access", "read", "file"), ("temporary_path_access", "readWrite", "directory"),
                ("read_file", "read", "file")
            ]):
                task = invoke(root, "--terminal-approval", "followup", "first", "refuse-%d" % n,
                              "private-draft", "ask")["data"]["id"]
                assert take(sdk.dc_native_service_take(service))["id"] == task
                assert sdk.dc_native_service_bind(service, task.encode(), b"first", b"m0", b"")
                arguments = dict(path=str(base / "example"))
                if tool == "temporary_path_access":
                    arguments.update(scope=kind, access=action)
                assert sdk.dc_native_service_review_begin(service, task.encode(), tool.encode(), encode(arguments), 15000)
                master, slave = pty.openpty()
                try:
                    with subprocess.Popen([cli, "--desktop-data", str(root), "review", task], cwd=base,
                                          stdin=slave, stdout=slave, stderr=slave) as child:
                        try:
                            seen, end = b"", time.monotonic() + 9
                            while b"[y/N]" not in seen and time.monotonic() < end:
                                if select.select([master], [], [], .15)[0]:
                                    seen += os.read(master, 4096)
                            assert b"[y/N]" in seen and encode(arguments) in seen, seen
                            if tool == "temporary_path_access":
                                assert b"for this run" in seen and b"reuse" in seen, seen
                                assert b"Allow this exact call once?" not in seen
                            else:
                                assert b"Allow this exact call once?" in seen and b"reuse" not in seen
                            os.write(master, b"no\n")
                            while time.monotonic() < end:
                                result = sdk.dc_native_service_review_poll(service, task.encode(), 0)
                                if result >= 0:
                                    break
                                time.sleep(.05)
                            assert result == 0
                            assert sdk.dc_native_service_finish(service, task.encode(), b"failed", b"denied", 6, 0)
                            assert child.wait(timeout=4) == 1
                        finally:
                            if child.poll() is None:
                                child.terminate()
                finally:
                    os.close(master)
                    os.close(slave)
            assert not (base / "example").exists()
        finally:
            sdk.dc_native_service_close(service)
    print("PASS terminal path scope is distinct from one-call approval, three denials, no tool effects")


def wire(base):
    # 独立协议探针只接收本进程的只读请求，校验连接不变及到期、断线、换人时的行为。
    with desktop(base) as (root, catalog, request), socket.socket(socket.AF_UNIX) as server:
        path = Path(tempfile.gettempdir()) / ("s" + str(os.getpid()))
        server.bind(str(path))
        server.listen()
        server.settimeout(4)
        descriptor = root / "command-server.json"
        descriptor.write_bytes(encode(dict(protocol="dunlin.command.local.v1", socket=str(path))))
        descriptor.chmod(0o600)
        try:
            for case, code in (("complete", 0), ("invalid", 1), ("state", 1), ("flag", 1), ("chat", 1),
                               ("disconnect", 69), ("silent", 124), ("stalled", 69),
                               ("interrupt", -signal.SIGINT), ("switch", 69)):
                task = "task_probe"
                args = [cli, "--desktop-data", str(root), "wait", task, "1" if case == "silent" else "8"]
                started = time.monotonic()
                with subprocess.Popen(args, cwd=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
                    with closing(server.accept()[0]) as peer, peer.makefile("rb") as stream:
                        peer.settimeout(3)
                        for phase in ("queued", "waiting_credential", "running", "completed"):
                            call = json.loads(stream.readline())
                            assert call["method"] == "dunlin/command/status"
                            assert call["params"] == dict(task_id=task, limit=4), call
                            if case == "interrupt":
                                proc.send_signal(signal.SIGINT)
                                break
                            if case in ("silent", "stalled", "disconnect"):
                                if case == "disconnect":
                                    peer.shutdown(socket.SHUT_RDWR)
                                break
                            if case == "switch":
                                select_other(catalog)
                                phase = "completed"
                            job = dict(id=task, state=phase, text="private-write", cancel_requested=False,
                                       native_recovery_required=False, effects_may_have_occurred=True)
                            if case == "invalid":
                                job["id"] = "task_other"
                            elif case == "flag":
                                job["cancel_requested"] = "private-write"
                            elif case == "state":
                                job["state"] = "completed\0private-write"
                            elif case == "chat":
                                job["chat_id"] = "first\0private-write"
                            peer.sendall(encode(dict(jsonrpc="2.0", id=call["id"], result=dict(ok=True, data=job))) + b"\n")
                            if case != "complete":
                                break
                        out, err = proc.communicate(timeout=7 if case == "stalled" else 3)
                        assert proc.returncode == code and b"private-write" not in out + err, (case, proc.returncode, out, err)
                        elapsed = time.monotonic() - started
                        if case == "stalled":
                            assert 4.8 <= elapsed < 7
                        else:
                            assert elapsed < 3
                        assert not stream.read()
                        assert not select.select([server], [], [], 0)[0]
                        if case == "complete":
                            assert json.loads(out) == dict(ok=True, data=dict(id=task, state="completed",
                                cancel_requested=False, native_recovery_required=False, effects_may_have_occurred=True))
                        if case == "silent":
                            assert time.monotonic() - started >= .85 and json.loads(out)["data"]["error"] == "wait_timeout"
                        if case == "switch":
                            assert not out
            print("PASS status only, queued to completed, timeout, bad reply, disconnect, SIGINT, identity switch, no reconnect")
        finally:
            path.unlink()


if __name__ == "__main__":
    views = ("receipts", "grants", "goal", "schedules")
    cases = dict(wait=absent, locked=locked, waiting=waiting, scope=scope, wire=wire, audit=audit, plans=plans, invalid=invalid)
    for case in sys.argv[3:] or (*views, *cases):
        with tempfile.TemporaryDirectory(prefix="cli-readonly-") as folder:
            base = Path(folder).resolve()
            if case in views:
                empty(base, case)
            else:
                cases[case](base)
