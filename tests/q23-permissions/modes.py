"""持久会话审阅分流。只构造不存在的合成会话 ID，不请求启动或运行任何命令。"""
from contextlib import closing
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import permissions as q

absent = "0" * 64
tool = "shell_session_close"


class CloseOnly(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.client_address[0] == "127.0.0.1" and self.headers.get("Authorization") is None
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        choices = {entry["function"]["name"] for entry in body["tools"]}
        last = body["messages"][-1]
        assert tool in choices and last["role"] in ("user", "tool")
        self.server.calls.append(last["role"])
        q.log("LOCAL", sorted(choices), last)
        if last["role"] == "user":
            assert last["content"] == "close-absent"
            call = dict(type="function", id="absent%d" % len(self.server.calls),
                        function=dict(name=tool, arguments=json.dumps(dict(session_id=absent))))
            if body.get("stream"):
                call["index"] = 0
            message = dict(role="assistant", content=None, tool_calls=[call])
            finish = "tool_calls"
        else:
            assert "unavailable" in last["content"]
            message, finish = dict(role="assistant", content="fixture-finished"), "stop"
        if body.get("stream"):
            first = json.dumps(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
            last = json.dumps(dict(choices=[dict(index=0, delta={}, finish_reason=finish)]))
            payload = ("data: " + first + "\n\ndata: " + last + "\n\ndata: [DONE]\n\n").encode()
        else:
            payload = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def rejected(root, call, task):
    state = q.wait_state(call, task, "waiting_approval")
    with q.review(root, task) as (p, read, master):
        prompt = read(b"[y/N]")
        assert tool.encode() in prompt and absent.encode() in prompt
        os.write(master, b"no\n")
        assert p.wait(timeout=12) == 1
    result = q.wait_state(call, task, "failed")
    assert result["diagnostic"]["status"] == "denied"
    assert q.journal(root, task)["state"] == "denied"
    return state["chat_id"]


def receipt(root, call, chat, expected, forced, confirmed, seen):
    selected = call("permissions", chat)["mode"]
    item = call("grant-list", chat, "history", "tool=" + tool)["grants"][0]
    assert selected == expected and item["allowed"] is confirmed and not item["active"]
    with closing(q.grants.fixture_connect(root / "conversations.sqlite")) as db, db:
        row = db.execute("SELECT rule,via,decision,model FROM grant_risk_v2 WHERE grant_id=?", (item["id"],)).fetchone()
        # 运行标识是文本，按字典序会串到同聊天的上一轮。私有库每次只提交一轮，必须恰好多出一条快照。
        runs = db.execute("SELECT id,chat,json_extract(snapshot,'$._permission_mode'),"
                          "json_extract(snapshot,'$.desktop_terminal_review') FROM run_records "
                          "ORDER BY started,rowid").fetchall()
    new = [r for r in runs if r[0] not in seen]
    q.log("RUNS", runs, new)
    assert len(new) == 1 and len(runs) == len(seen) + 1 and new[0][1] == chat
    seen.add(new[0][0])
    mode = new[0][2:]
    q.log("RESULT", chat, selected, forced, mode, row, item)
    assert row[0] == "builtin-action" and not row[3]
    assert mode[0] == expected
    assert mode[1] == (1 if forced else None)
    if confirmed:
        assert row[1:3] == ("host_policy", "allow")
        assert item["via"] == item["policySource"] == "host_policy"
        assert item["executionStatus"] == "failed"
    else:
        assert item["status"] == item["executionStatus"] == "denied"
        assert row[1] == "host_envelope" and "via" not in item
    return item["id"]


def setup(base, root):
    f = q.grants.Fixture(base)
    f.root = root
    return f


def modes():
    saved, forced = "--chat-permissions", "--terminal-approval"
    with q.run_peer(CloseOnly) as (base, root, work, call, peer), closing(setup(base, root)) as f:
        for chat in ("request", "agent"):
            assert f.review("shell-set", chat, "on", word="enable")["enabled"]
        with q.controls.running_owner(base, root):
            results, seen = set(), set()
            for chat, option, allowed in (("request", saved, False), ("agent", saved, True), ("agent", forced, False)):
                assert call("permissions", chat)["mode"] == chat
                assert call("shell-status", chat)["enabled"]
                label = "case-%d" % len(results)
                task = call(option, "followup", chat, label, "close-absent", "ask")["data"]["id"]
                if allowed:
                    final = q.wait_state(call, task, "completed", "failed")
                    assert not q.journal(root, task)
                    q.log("SAVED", final)
                else:
                    assert rejected(root, call, task) == chat
                record = receipt(root, call, chat, chat, option == forced, allowed, seen)
                assert record not in results
                results.add(record)
        assert peer.calls.count("user") == 3
        assert call("permissions", "agent")["mode"] == "agent"
        for chat in ("request", "agent"):
            assert not f.review("shell-clear", chat, word="disable")["enabled"]
        assert [p.name for p in work.iterdir()] == ["source.txt"]
        q.log("PASS owner", peer.calls, sorted(results))


def gui():
    seen = set()
    with q.run_peer(CloseOnly) as (base, root, work, call, peer), closing(setup(base, root)) as f:
        # 保持辅助连接到本次互读结束，避免最后一次只读审计在退出时连同 WAL 一起清理。
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        for chat in ("request", "agent"):
            assert f.review("shell-set", chat, "on", word="enable")["enabled"]
            if chat == "agent":
                q.swift("enabled", base, root, peer.server_port)
            q.swift("close-" + chat, base, root, peer.server_port)
            receipt(root, call, chat, chat, False, chat == "agent", seen)
            assert not f.review("shell-clear", chat, word="disable")["enabled"]
            if chat == "agent":
                q.swift("disabled", base, root, peer.server_port)
        assert peer.calls == ["user", "user"] and [p.name for p in work.iterdir()] == ["source.txt"]
        q.log("PASS signed GUI", peer.calls, "no shell process")


def per_task():
    with q.run_peer(CloseOnly) as (base, root, work, call, peer):
        flags = ("--terminal-approval", "--persistent-shell")
        first = ("start", "local", "wire", "q23-shell-start", "close-absent", "proj")
        second = ("followup", "agent", "q23-shell-follow", "close-absent", "ask")
        for invalid in (("--persistent-shell", *first), (*flags, "--ptc-only", *first),
                        ("--chat-permissions", "--persistent-shell", *second), (*flags, *second[:-1], "none")):
            call(*invalid, code=64)
        assert not peer.calls
        with q.controls.running_owner(base, root):
            events, seen = set(), set()
            for request in (first, second):
                task = call(*flags, *request)["data"]["id"]
                chat = rejected(root, call, task)
                event = q.journal(root, task)
                assert event["id"] not in events
                events.add(event["id"])
                receipt(root, call, chat, "request" if request == first else "agent", True, False, seen)
                assert call("shell-status", chat) == dict(identity="local", chat=chat, supported=True, enabled=False)
                assert call(*flags, *request)["data"]["id"] == task
                assert call(flags[0], *request, code=1)["data"]["error"] == "request_id_conflict"
        assert peer.calls == ["user", "user"] and [p.name for p in work.iterdir()] == ["source.txt"]
        q.log("PASS per-task", sorted(events), peer.calls)


if __name__ == "__main__":
    before = q.identity()
    assert q.grants.shell_host(q.cli)
    q.log("INPUT", sys.argv, before, hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
    with q.trace():
        {"owner": modes, "task": per_task, "gui": gui}[sys.argv[3]]()
    assert q.identity() == before
