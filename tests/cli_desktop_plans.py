"""在隔离身份中联测计划审阅、持久化目标和真实命令宿主。模型只接入回环夹具。"""
from contextlib import closing, contextmanager
import hashlib
import http.server
import json
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import cli, sdk, data, encode, P, S
from desktop_fixture_sqlite import connect


class Suite:
    def __init__(self, base):
        self.root, self.work = base / "desktop", base / "work"
        self.root.mkdir(mode=0o700)
        self.work.mkdir(mode=0o700)
        self.env = dict(PATH=os.environ["PATH"], HOME=str(base), CFFIXED_USER_HOME=str(base),
                        TMPDIR=str(base), XDG_CONFIG_HOME=str(base), XDG_DATA_HOME=str(base),
                        NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        self.base = [cli, "--json", "--desktop-data", str(self.root)]

    @contextmanager
    def owner(self):
        catalog = sdk.dc_identity_open(os.fsencode(self.root))
        store = sdk.dc_open(os.fsencode(self.root))
        assert catalog and store
        try:
            yield store
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)

    @staticmethod
    def ask(store, op, chat="qa", **fields):
        if chat:
            fields["chat"] = chat
        return data(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))

    def read(self, op, chat="qa"):
        return data(sdk.dc_read_view(os.fsencode(self.root), encode(dict(op=op, chat=chat))))

    def cmd(self, *args, code=0, stdin=b"", identity="local", tty=None, check=None):
        flags = ["--identity", identity] if identity else []
        command = self.base + flags + list(args)
        if tty is None:
            child = subprocess.run(command, env=self.env, cwd=self.root.parent, input=stdin,
                                   capture_output=True, timeout=20)
            output, detail = child.stdout, child.stderr
        else:
            # 只确认夹具自身的配置修改。模型提出的工具只允许走拒绝或中断分支。
            master, slave = pty.openpty()
            child = subprocess.Popen(command, env=self.env, cwd=self.root.parent, stdin=slave, stderr=slave,
                                     stdout=subprocess.PIPE)
            os.close(slave)
            detail = b""
            try:
                for prompt, answer in tty:
                    end = time.monotonic() + 18
                    while prompt not in detail and time.monotonic() < end:
                        if not select.select([master], [], [], .1)[0]:
                            if child.poll() is not None:
                                break
                            continue
                        try:
                            chunk = os.read(master, 8192)
                        except OSError:
                            break
                        if not chunk:
                            break
                        detail += chunk
                    assert prompt in detail, (args, detail[-200:], child.poll())
                    if check:
                        check(child, prompt)
                    if answer is None:
                        child.kill()
                        break
                    assert answer not in (b"allow", b"approve")
                    os.write(master, answer+b"\n")
                output = child.communicate(timeout=25)[0]
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
                os.close(master)
        assert child.returncode == code, (args, child.returncode, output[:350], detail[-240:])
        assert not any(s in output + detail for s in (b"PRIVATE_ROUTE", b"PRIVATE_SYSTEM", b"PRIVATE_GOAL",
                                                       b"127.0.0.1", b"credentialID", b"PRIVATE_ASSISTANT"))
        if code or not {"plan-review", "plan-draft"}.intersection(args):
            assert b"PLAN_PRIVATE" not in output and b"FEEDBACK_PRIVATE" not in output
        if not output:
            assert code in (64, -signal.SIGKILL) and detail
            return
        assert len(output.splitlines()) == 1
        result = json.loads(output)
        if code:
            assert result["status"] == "error", result
        else:
            assert result["identity"] == "local" and result["chat"] in args
        return result


YES = [(b"[y/N]", b"y")]
NO = [(b"[y/N]", b"n")]


def rev(n):
    return "--revision", str(n)


def plans(s):
    cmd = s.cmd
    help_text = subprocess.check_output([cli, "help"], env=s.env, cwd=s.root.parent, timeout=10)
    for name in (b"goal-run", b"goal-clear", b"goal-history", b"plan-mode", b"plan-review", b"plan-restore"):
        assert name in help_text
    before = b"# PLAN_PRIVATE\n\n\xe9\xaa\x8c\xe6\x94\xb6\n"
    sha = hashlib.sha256(before).hexdigest()
    with s.owner() as store:
        for name in (b"qa", b"other"):
            assert sdk.dc_add_chat(store, name, name, os.fsencode(s.work))
        assert cmd("plan-draft", "qa")["plan"] == ""
        assert cmd("plan-status", "qa")["revision"] == 0
        assert cmd("plan-history", "qa")["items"] == []
        assert cmd("goal-history", "qa")["rounds"] == []
        cmd(*rev(0), "plan-mode", "qa", "on", code=69)
    cmd("plan-draft", "qa", identity=None, code=64)
    cmd("goal-history", "qa", identity="other", code=69)
    for args in [("plan-status", "../qa"), ("plan-review", "qa", "0"), ("plan-history", "qa", "-1"),
                 ("plan-history", "qa", str(2**63)), ("plan-raw", "qa"), ("plan-save", "qa"),
                 (*rev(0), "plan-status", "qa"), ("--stdin", "plan-draft", "qa"),
                 (*rev(1), "plan-mode", "qa", "true"), (*rev(0), "plan-submit", "qa"),
                 (*rev(1), "plan-dismiss", "qa", "1", sha.upper()), ("--stdin", "goal-history", "qa"),
                 ("--permissions", "agent", "plan-draft", "qa"), ("--terminal-approval", "plan-history", "qa")]:
        cmd(*args, code=64)
    for bad in (b"", b"  ", b"x\0y", b"\xff", b"a"*16385):
        cmd(*rev(0), "--stdin", "plan-save", "qa", stdin=bad, code=64)
    maximum = b"# " + b"x"*16380 + b"\r\n"
    assert cmd(*rev(0), "--stdin", "plan-save", "other", stdin=maximum)["bytes"] == 16384
    assert cmd("plan-draft", "other")["plan"].encode() == maximum
    cmd(*rev(0), "--stdin", "plan-save", "qa", stdin=b"## not H1")
    cmd(*rev(1), "plan-submit", "qa", code=1)
    mode = cmd(*rev(0), "plan-mode", "qa", "on")
    assert mode["active"] and mode["wanted"] and mode["revision"] == 1
    cmd(*rev(1), "plan-submit", "qa", code=1)
    cmd(*rev(0), "--stdin", "plan-save", "qa", stdin=before, code=69)
    saved = cmd(*rev(1), "--stdin", "plan-save", "qa", stdin=before)
    assert saved["draftRevision"] == 2 and saved["bytes"] == len(before) and "plan" not in saved
    assert cmd("plan-draft", "qa")["plan"].encode() == before
    r = cmd(*rev(2), "plan-submit", "qa")
    assert r["sha256"] == sha and r["state"] == "submitted" and "plan" not in r
    rid = str(r["id"])
    assert cmd("plan-review", "qa", rid)["plan"].encode() == before
    cmd("plan-review", "other", rid, code=1)
    cmd(*rev(2), "plan-submit", "qa", code=69)
    cmd(*rev(2), "plan-approve", "qa", rid, sha, code=64, stdin=b"y\n")
    cmd(*rev(2), "plan-approve", "qa", rid, "a"*64, code=69, tty=[])
    cmd(*rev(2), "plan-approve", "qa", rid, sha, code=1, tty=NO)
    cmd(*rev(2), "--stdin", "plan-return", "qa", rid, sha, stdin=b"x"*4097, code=64)
    assert cmd("plan-draft", "qa")["pendingReview"]["id"] == r["id"]
    feedback = "FEEDBACK_PRIVATE 请补全\n".encode()
    assert cmd(*rev(2), "--stdin", "plan-return", "qa", rid, sha, stdin=feedback)["state"] == "returned"
    assert cmd("plan-review", "qa", rid)["feedback"].encode() == feedback
    cmd(*rev(2), "plan-return", "qa", rid, sha, code=69)
    cmd(*rev(2), "plan-clear", "qa", code=64, stdin=b"y\n")
    assert cmd(*rev(2), "plan-clear", "qa", tty=YES)["bytes"] == 0
    cmd(*rev(3), "plan-restore", "qa", rid, sha, code=1, tty=NO)
    assert cmd(*rev(3), "plan-restore", "qa", rid, sha, tty=YES)["draftRevision"] == 4
    assert cmd("plan-draft", "qa")["plan"].encode() == before
    later = cmd(*rev(4), "plan-submit", "qa")
    assert later["id"] != r["id"]
    cmd(*rev(4), "plan-dismiss", "qa", str(later["id"]), sha, tty=YES)
    cmd(*rev(4), "--stdin", "plan-save", "qa", stdin=before)
    last = cmd(*rev(5), "plan-submit", "qa")
    assert cmd(*rev(5), "plan-approve", "qa", str(last["id"]), sha, tty=YES)["state"] == "approved"
    assert cmd("plan-status", "qa")["active"] is False and not s.read("grants.list")
    assert [it["state"] for it in cmd("plan-history", "qa")["items"]] == ["approved","dismissed","returned"]
    assert s.read("plan.draft.get", "other") == dict(draftRevision=1, plan=maximum.decode())
    print("PASS held-writer reads, bounded inputs, stale/double/cross-chat decisions, private detail, restore, no tool grant")

    def change(_, prompt):
        assert prompt == b"[y/N]"
        with s.owner() as db:
            s.ask(db, "plan.draft.save", draftRevision=5, plan="# Newer")
    cmd(*rev(5), "plan-clear", "qa", tty=YES, check=change, code=69)
    assert cmd("plan-draft", "qa")["plan"] == "# Newer"
    with s.owner() as db:
        s.ask(db, "plan.set", revision=2, enabled=True)
        for i in range(21):
            v = s.ask(db, "plan.draft.save", draftRevision=i+6, plan="# PLAN_PRIVATE "+str(i))
            s.ask(db, "plan.draft.submit", draftRevision=v["draftRevision"])
        page = cmd("plan-history", "qa")
        tail = cmd("plan-history", "qa", str(page["nextBefore"]))
        assert len(page["items"]) == 20 and len(tail["items"]) == 4 and "nextBefore" not in tail
        ids = [row["id"] for row in page["items"]+tail["items"]]
        assert ids == sorted(set(ids), reverse=True)
        assert cmd("plan-review", "qa", rid)["feedback"].encode() == feedback
    cmd(*rev(3), "plan-mode", "qa", "off", tty=YES)
    assert cmd("plan-history", "qa")["items"][0]["state"] == "superseded"
    print("PASS confirmation race rejected, fresh draft intact, 24 reviews paged once, off supersedes pending draft")
    def identity_change(_, prompt):
        assert prompt == b"[y/N]"
        catalog = sdk.dc_identity_open(os.fsencode(s.root))
        assert catalog
        try:
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="alternate",
                        name="Alternate", kind="person", members=[]))))
            for selected in ("alternate", "local"):
                epoch = next(r["epoch"] for r in rows if r["id"] == selected)
                rows = data(sdk.dc_identity_request(catalog, encode(dict(op="select", id=selected, epoch=epoch))))
        finally:
            sdk.dc_identity_close(catalog)
    cmd(*rev(27), "plan-clear", "qa", tty=YES, check=identity_change, code=69)
    assert cmd("plan-draft", "qa")["draftRevision"] == 27
    with s.owner(), closing(connect(s.root / "conversations.sqlite")) as db, db:
        db.execute("UPDATE chat_plan_reviews SET body='# Changed' WHERE id=?", (r["id"],))
    cmd("plan-review", "qa", rid, code=1)
    cmd(*rev(27), "plan-restore", "qa", rid, sha, code=69, tty=[])
    assert cmd("plan-draft", "qa")["draftRevision"] == 27
    print("PASS identity switched away and back during confirmation, altered history rejected without restoring")


def manage(s):
    cmd = s.cmd
    goal = cmd("--stdin", "goal-create", "qa", "3", stdin=b"PRIVATE_GOAL")["goal"]
    key = goal["id"]
    cmd(*rev(9007199254740990), "goal-run", "qa", key, code=64, tty=[])
    cmd(*rev(1), "goal-block", "qa", key, code=64)
    cmd(*rev(1), "--stdin", "goal-block", "qa", key, stdin=b"X"*4097, code=64)
    cmd(*rev(1), "goal-run", "qa", key, stdin=b"y\n", code=64)
    assert cmd(*rev(1), "--stdin", "goal-block", "qa", key, stdin=b"Wait")["goal"]["phase"] == "blocked"
    assert s.read("goal.get")["blockedReason"] == dict(code="user-reported", message="Wait")
    assert cmd(*rev(2), "goal-resume", "qa", key)["scheduled"] is False
    assert cmd(*rev(3), "goal-pause", "qa", key)["goal"]["phase"] == "paused"
    cmd(*rev(4), "goal-complete", "qa", key, tty=NO, code=1)
    assert cmd(*rev(4), "goal-complete", "qa", key, tty=YES)["goal"]["phase"] == "complete"
    cmd(*rev(5), "goal-run", "qa", key, tty=[], code=1)
    cmd(*rev(5), "goal-clear", "qa", key, code=64)
    cmd(*rev(4), "goal-clear", "qa", key, tty=[], code=69)
    with s.owner():
        cmd(*rev(5), "goal-clear", "qa", key, tty=YES, code=69)
    assert cmd(*rev(5), "goal-clear", "qa", key, tty=YES)["goal"] is None
    assert s.read("goal.get") is None
    new_id = cmd("--stdin", "goal-create", "qa", "3", stdin=b"PRIVATE_GOAL")["goal"]["id"]
    assert key != new_id
    cmd(*rev(1), "goal-clear", "qa", key, code=69, tty=[])
    assert cmd("goal-history","qa")["goal"]["id"] == new_id
    print("PASS existing goal commands preserved, user block, pause, complete, clear and replaced ID protection")


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            self.respond()
        except (BrokenPipeError, ConnectionResetError):
            if self.server.scenario != "interrupt":
                self.server.errors.append("unexpected disconnect")
        except Exception as exc:
            self.server.errors.append(repr(exc))
            self.send_error(400)

    def respond(self):
        server = self.server
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        server.calls += 1
        assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
        assert payload["model"] == "wire-model"
        messages = payload["messages"]
        assert any("PRIVATE_SYSTEM" in m.get("content", "") for m in messages if m["role"] == "system")
        start = max(i for i,m in enumerate(messages) if m["role"] == "user")
        assert "PRIVATE_GOAL" in messages[start]["content"]
        tools = {t["function"]["name"] for t in payload.get("tools", [])}
        tail = [m["content"] for m in messages[start+1:] if m["role"] == "tool"]
        case = server.scenario
        if case == "unbound":
            assert not tools.intersection({"get_goal", "update_goal", "exit_plan_mode"})
        if case == "interrupt":
            server.entered.set()
            assert server.release.wait(15)
        if case == "failure":
            self.send_error(400, "PRIVATE_ASSISTANT")
            return
        name, args = None, {}
        if case in ("complete","blocked"):
            assert {"get_goal", "update_goal"} <= tools
            if not tail:
                name = "get_goal"
            elif len(tail) == 1:
                g = json.loads(tail[0])["goal"]
                name, args = "update_goal", dict(action=case, goal_id=g["id"], revision=g["revision"])
                if case == "blocked":
                    args["blocked_reason"] = "PRIVATE_BLOCKER"
            else:
                server.responses.append(json.loads(tail[-1]))
        elif sys.platform == "darwin" and case in ("saved", "deny"):
            # 签名产品绑定工作区后通过项目命令写入，保留真实终端拒绝和文件副作用断言。
            assert "shell" in tools and "write_file" not in tools, sorted(tools)
            if not tail:
                command = ("printf test-saved > saved-mode.txt" if case == "saved"
                           else "printf unauthorized > must-not-exist")
                name, args = "shell", dict(command=command)
            else:
                server.responses.append(tail[-1])
        elif case == "saved":
            assert "write_file" in tools
            if not tail:
                name, args = "write_file", dict(path="saved-mode.txt", text="test-saved", expected_sha256="new")
        elif case == "deny":
            assert "write_file" in tools
            if not tail:
                name, args = "write_file", dict(path="must-not-exist", text="unauthorized", expected_sha256="new")
            else:
                server.responses.append(tail[-1])
        elif case == "plan":
            assert "exit_plan_mode" in tools
            assert any("Plan mode is active" in m["content"] for m in messages if m["role"] == "system")
            if not tail:
                name, args = "exit_plan_mode", dict(plan="# Live\nModel proposal")
            else:
                server.responses.append(tail[-1])
        if name:
            call = dict(id=f"fixture-{server.calls}", index=0, type="function",
                        function=dict(name=name, arguments=json.dumps(args)))
            message = dict(role="assistant", content=None, tool_calls=[call])
        else:
            message = dict(role="assistant", content="PRIVATE_ASSISTANT")
        choice = dict(index=0, finish_reason="tool_calls" if name else "stop")
        if payload.get("stream"):
            choice["delta"] = message
            body = b"data: " + encode(dict(choices=[choice])) + b"\n\ndata: [DONE]\n\n"
            mime = "text/event-stream"
        else:
            choice["message"] = message
            body = encode(dict(choices=[choice]))
            mime = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def execute(s, peer):
    cmd = s.cmd
    peer.calls, peer.errors, peer.responses = 0, [], []
    endpoint = f"http://127.0.0.1:{peer.server_port}/v1"
    with s.owner() as db:
        route = dict(endpoint=endpoint, authentication="none", protocolName="chat")
        provider = dict(route, id="provider", name="PRIVATE_ROUTE", routeID="fixture")
        profile = dict(route, id="profile", providerID="provider", name="Fixture", model="wire-model",
                       maxOutput=256, contextLimit=65536, contextBudget=65536, maxRounds=8,
                       systemPrompt="PRIVATE_SYSTEM")
        s.ask(db, "config.save", chat=None, revision=0, providers=[provider], models=[profile])

    def create(chat, budget, unbound=False):
        with s.owner() as db:
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), b"" if unbound else os.fsencode(s.work))
            s.ask(db, "chats.update", chat=None, id=chat, field="model", value="profile")
        return cmd("--stdin", "goal-create", chat, str(budget), stdin=b"PRIVATE_GOAL")["goal"]["id"]

    def run(chat, key, revision, case="budget", **kw):
        peer.scenario = case
        kw.setdefault("tty", YES)
        try:
            return cmd(*kw.pop("flags", ()), *rev(revision), "goal-run", chat, key, **kw)
        except AssertionError:
            rows = s.read("goal.rounds", chat)
            print("FAIL", chat, case, "requests", peer.calls, "rounds",
                  [(r["round"], r["status"], r["reason"]) for r in rows])
            raise
        finally:
            assert not peer.errors, peer.errors

    for chat in ("queued", "attached", "submitted"):
        key = create(chat, 2)
        with s.owner() as db:
            if chat == "queued":
                sdk.dc_chat_draft_request.argtypes, sdk.dc_chat_draft_request.restype = [P,S], P
                queued = data(sdk.dc_chat_draft_request(db, encode(dict(op="chat.followups.enqueue",
                    chat=chat, id="dddddddd-dddd-4ddd-addd-dddddddddddd", text="Queued user input"))))
                assert queued["count"] == 1
            elif chat == "attached":
                file = s.work / "waiting.txt"
                file.write_text("Pending attachment")
                s.ask(db, "attachments.stageFile", chat, path=str(file), format="text")
            else:
                s.ask(db, "plan.set", chat, enabled=True, revision=0)
                s.ask(db, "plan.draft.save", chat, draftRevision=0, plan="# Waiting")
                s.ask(db, "plan.draft.submit", chat, draftRevision=1)
        run(chat, key, 1, tty=[], code=1)
        assert not peer.calls and s.read("goal.get", chat)["revision"] == 1
    assert len(s.read("attachments.pendingList", "attached")["items"]) == 1
    assert s.read("chat.followups.list", "queued")["count"] == 1
    assert s.read("plan.draft.get", "submitted")["pendingReview"]["state"] == "submitted"
    print("PASS queued text, attachment and pending review prevent activation before any model call")

    key = create("cap", 2)
    run("cap", key, 1, tty=NO, code=1)
    run("cap", key, 2, tty=[], code=69)
    assert s.read("goal.get", "cap")["revision"] == 1 and peer.calls == 0
    with s.owner() as db:
        s.ask(db, "chats.update", chat=None, id="cap", field="draft", value="User first")
    run("cap", key, 1, tty=[], code=1)
    with s.owner() as db:
        s.ask(db, "chats.update", chat=None, id="cap", field="draft", value="")
    assert not peer.calls
    budget = run("cap", key, 1)
    assert budget["roundsRun"] == 2 and budget["stop"] == "round_budget" and peer.calls == 2
    assert budget["goal"]["phase"] == "blocked" and budget["goal"]["revision"] == 3
    history = cmd("goal-history", "cap")["rounds"]
    assert [it["round"] for it in history] == [2,1] and [it["reason"] for it in history] == ["round_budget","continue"]
    assert all("blocker" not in it and "run" not in it for it in history)
    run("cap", key, 3, tty=[], code=1)
    with s.owner() as db:
        old = s.ask(db, "goal.get", "cap")
        assert old["activation"] == "disarmed" and old["blockedReason"]["code"] == "round-limit"
    assert cmd(*rev(3), "goal-limit", "cap", key, "5")["goal"]["revision"] == 4
    complete = run("cap", key, 4, "complete")
    assert complete["stop"] == "goal_complete" and complete["roundsRun"] == 1
    assert complete["goal"]["roundsStarted"] == 3 and complete["goal"]["phase"] == "complete"
    if sys.platform == "darwin":
        # 工具回执早于最终模型响应。分开验证中途未完成和关闭进程后的真实终态。
        intent = peer.responses[-1]["goal"]
        assert peer.calls == 5 and intent["phase"] == "active" and intent["completionPending"] is True
        assert intent["id"] == key and intent["revision"] == 5
        settled = s.read("goal.get", "cap")
        assert settled["phase"] == "complete" and settled["revision"] == 6 and settled["id"] == key
        assert "completionPending" not in settled
        assert s.read("goal.rounds", "cap")[0]["status"] == "completed"
    else:
        assert peer.calls == 5 and peer.responses[-1]["goal"]["phase"] == "complete"
    run("cap", key, 6, tty=[], code=1)
    assert peer.calls == 5 and s.read("goal.rounds","cap")[0]["reason"] == "goal_complete"
    print("PASS terminal activation, draft priority, two real budget rounds, cold reopen, increased limit, get_goal/update_goal completion")

    key = create("unbound", 1, unbound=True)
    count = peer.calls
    assert run("unbound", key, 1, "unbound")["stop"] == "round_budget" and peer.calls == count+1
    assert cmd(*rev(3), "goal-complete", "unbound", key, tty=YES)["goal"]["phase"] == "complete"
    print("PASS unbound chat preserves desktop tool limits and stops at budget, manual completion remains possible")

    key = create("route", 2)
    count = peer.calls
    def change_model(_, prompt):
        assert prompt == b"[y/N]"
        with s.owner() as db:
            changed = dict(profile, model="replaced")
            s.ask(db, "config.save", chat=None, revision=1, providers=[provider], models=[changed])
    run("route", key, 1, check=change_model, code=69)
    assert s.read("goal.get", "route")["revision"] == 1 and count == peer.calls
    with s.owner() as db:
        s.ask(db, "config.save", chat=None, revision=2, providers=[provider], models=[profile])
    print("PASS registry change during terminal confirmation rejected before activation or model dispatch")

    key = create("block", 5)
    blocked = run("block", key, 1, "blocked")
    assert blocked["stop"] == "goal_blocked" and blocked["roundsRun"] == 3
    assert [it["error"] for it in peer.responses[-3:-1]] == ["goal_blocker_needs_confirmation"]*2
    assert b"PRIVATE_BLOCKER" not in encode(cmd("goal-history", "block"))
    assert s.read("goal.get","block")["blockedReason"]["message"] == "PRIVATE_BLOCKER"
    assert cmd(*rev(3), "goal-clear", "block", key, tty=YES)["goal"] is None
    assert len(cmd("goal-history","block")["rounds"]) == 3
    print("PASS model blocker needs three matching rounds, private blocker withheld, clear retains round history")

    key = create("deny", 1)
    with s.owner() as db:
        s.ask(db, "permissions.set", "deny", mode="agent")
    # 直接拒绝发生在工具执行前，桌面循环以 denied 结束，不能当作正常耗尽预算。
    count = peer.calls
    denied = run("deny", key, 1, "deny", tty=YES+[(b"[deny]", b"deny")], code=1)
    assert "denied" in denied["text"] and not (s.work / "must-not-exist").exists()
    rejected, = cmd("goal-history", "deny")["rounds"]
    assert rejected["status"] == rejected["reason"] == "denied" and peer.calls == count+1
    assert s.read("permissions.get", "deny")["mode"] == "agent"
    grants = s.read("grants.list", "deny")
    assert len(grants) == 1 and not grants[0]["allowed"] and grants[0]["status"] == "denied"
    print("PASS per-action terminal denial even in agent mode, no file effect, mode preserved")

    key = create("saved", 1)
    with s.owner() as db:
        s.ask(db, "permissions.set", "saved", mode="agent")
    run("saved", key, 1, "saved", flags=("--chat-permissions",))
    assert (s.work / "saved-mode.txt").read_text() == "test-saved"
    assert s.read("permissions.get", "saved")["mode"] == "agent"
    print("PASS explicit saved chat mode in goal-run performs one ordinary workspace write without terminal tool approval")

    key = create("live", 1)
    cmd(*rev(0), "plan-mode", "live", "on")
    reviewed = run("live", key, 1, "plan", tty=YES+[(b"[dismiss]", b"return Scope first")])
    assert reviewed["stop"] == "round_budget" and "Scope first" in peer.responses[-1]
    row, = cmd("plan-history", "live")["items"]
    assert row["state"] == "returned" and "draftRevision" not in row
    assert cmd("plan-review", "live", str(row["id"]))["feedback"] == "Scope first"
    assert not s.read("grants.list", "live")
    cmd(*rev(1), "plan-approve", "live", str(row["id"]), row["sha256"], tty=[], code=69)
    assert cmd(*rev(0), "plan-restore", "live", str(row["id"]), row["sha256"], tty=YES)["draftRevision"] == 1
    assert cmd("plan-draft", "live")["plan"] == "# Live\nModel proposal"
    print("PASS live plan routed through exact review, feedback delivered, history can only restore a new draft")

    key = create("fail", 3)
    count = peer.calls
    run("fail", key, 1, "failure", code=1)
    assert peer.calls == count+1
    assert cmd("goal-history","fail")["rounds"][0]["status"] == "failed"
    with s.owner() as db:
        assert s.ask(db, "goal.get", "fail")["activation"] == "disarmed"
    assert peer.calls == count+1
    print("PASS provider failure leaves one failed round, no secret or response echo, no retry on reopen")

    key = create("rollback", 2)
    # 让桌面宿主最后关闭数据库，保留 GUI 只读快照所需的 WAL 共享索引。
    with s.owner(), closing(connect(s.root / "conversations.sqlite")) as db, db:
        db.execute("CREATE TRIGGER reject_owned_round BEFORE INSERT ON chat_goal_rounds "
                   "WHEN NEW.chat='rollback' BEGIN SELECT RAISE(ABORT,'owned fixture'); END")
    count = peer.calls
    run("rollback", key, 1, code=1)
    assert peer.calls == count and not cmd("goal-history","rollback")["rounds"]
    print("PASS refused admission leaves zero model requests and no claimed round")

    key = create("cancel", 4)
    peer.entered, peer.release = threading.Event(), threading.Event()
    def interrupt(child, _):
        def worker():
            if peer.entered.wait(12):
                child.send_signal(signal.SIGINT)
                peer.release.set()
        threading.Thread(target=worker, daemon=True).start()
    stopped = run("cancel", key, 1, "interrupt", check=interrupt)
    assert stopped["stop"] == "paused" and stopped["goal"]["phase"] == "paused"
    assert s.read("goal.rounds","cancel")[0]["status"] == "cancelled"
    assert run("cancel", key, stopped["goal"]["revision"], "complete")["goal"]["roundsStarted"] == 2
    print("PASS SIGINT pauses an admitted turn, explicit restart uses the remaining budget without replay")

    key = create("crash", 3)
    cmd(*rev(0), "plan-mode", "crash", "on")
    count = peer.calls
    def observe(_, prompt):
        if prompt == b"[dismiss]":
            assert cmd("plan-history", "crash")["items"][0]["state"] == "reviewing"
            assert cmd("goal-history", "crash")["rounds"][0]["status"] == "running"
    run("crash", key, 1, "plan", tty=YES+[(b"[dismiss]", None)], code=-signal.SIGKILL, check=observe)
    with s.owner() as db:
        assert s.ask(db, "goal.get", "crash")["activation"] == "disarmed"
    record, = cmd("goal-history","crash")["rounds"]
    assert record["reason"] == "owner_recovered" and record["status"] == "interrupted"
    assert cmd("plan-history", "crash")["items"][0]["state"] == "interrupted"
    run("crash", key, 2, tty=[], code=1)
    assert peer.calls == count+1 and not s.read("grants.list","crash")
    print("PASS kill during live review, read while writer active, reopen disarmed, no replay of interrupted turn")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="plans-") as temp:
        suite = Suite(Path(temp).resolve())
        plans(suite)
        manage(suite)
        with http.server.HTTPServer(("127.0.0.1",0), Model) as peer:
            thread = threading.Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                execute(suite, peer)
            finally:
                peer.shutdown()
                thread.join()
