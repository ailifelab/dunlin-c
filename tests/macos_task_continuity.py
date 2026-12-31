"""macOS 共享 C 回合，在隔离聊天、真实文件、SQLite 和受控回环模型上验证续跑与反馈。"""
import argparse
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys
import threading
import traceback

from desktop_fixture_sqlite import isolated_sqlite
from macos_authorization_v2_flow import AP, CA, EV, Hooks, P, S, SDK, wire


def plan(done, total=3):
    return "todo_write", {"todos": [
        dict(content=f"步骤 {i+1} 核对固定项目文件",
             status="completed" if i < done else "in_progress" if i == done else "pending")
        for i in range(total)]}


READ = ("read_file", dict(path="a.txt"))
SECOND = ("read_file", dict(path="b.txt"))
WRITE = ("write_file", dict(path="receipt.txt", text="isolated receipt", expected_sha256="new"))
STALE = ("write_file", dict(path="a.txt", text="new value", expected_sha256="new"))
REPAIRED = ("write_file", dict(path="a.txt", text="new value",
                                expected_sha256=hashlib.sha256(b"a isolated fixture").hexdigest()))
WRONG = ("read_file", dict(path="absent.txt"))
UNRUN = ("read_file", dict(path=12))
PREMATURE = "我会继续核对。"
FALSE = "全部完成，所有检查通过。"
FINAL = "已核对固定夹具。"
QUESTION = "核对项目文件，按进度继续，禁止重复写入。完成后报告实测结果。"
STEPS = {
    "same-count-progress": [plan(0), READ, PREMATURE, SECOND, PREMATURE, plan(3), FINAL],
    "no-progress": [plan(1), READ, PREMATURE, FALSE],
    "same-read": [plan(1), READ, PREMATURE, READ, FALSE],
    "changed-label": [plan(1), READ, PREMATURE, plan(1, 4), FALSE],
    "unexecuted": [plan(0), UNRUN, plan(3), FALSE, FALSE],
    "failed-read": [plan(0), WRONG, plan(3), FALSE, FALSE],
    "repair": [plan(0), WRONG, READ, plan(3), FINAL],
    "repeat-plan": [plan(0)] * 18 + [FALSE],
    "effect-retry": [plan(0), WRITE, PREMATURE, WRITE, READ, plan(3), FINAL],
    "effect-retry-transport": [plan(0), WRITE, "503", WRITE, READ, plan(3), FINAL],
    "effect-retry-slice": [plan(0), WRITE] + [READ, SECOND]*3 + [WRITE, READ, plan(3), FINAL],
    "stale-write": [plan(0), STALE, SECOND, plan(3), FALSE, FALSE],
    "stale-unplanned": [STALE, FALSE],
    "stale-repair": [plan(0), STALE, READ, REPAIRED, plan(3), FINAL],
    "whitespace": [" \r\n\t　", FINAL],
    "whitespace-exhausted": ["  "] * 4,
    "empty": [plan(0), WRITE, "", READ, plan(3), FINAL],
    "disconnect": [plan(0), WRITE, "drop", READ, plan(3), FINAL],
    "server-error": [plan(0), WRITE, "503", READ, plan(3), FINAL],
    "exhausted": [plan(0), WRITE, "503", "503", "503"],
    "long-plan": [plan(0, 12), WRITE] + [
        item for i in range(12) for item in (("list_files", dict(path=f"dir-{i}")),
        plan(i+1, 12), PREMATURE if i < 11 else FINAL)],
}
STEPS["long-read"] = list(STEPS["long-plan"])
STEPS["long-read"][1] = READ


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            assert not self.headers.get("Authorization")
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = request["messages"]
            tail = messages[-1].get("content") or ""
            if tail.startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
                assert not request.get("tools")
                peer.summaries += 1
                step = json.dumps({"facts": []})
            else:
                assert not messages[0]["content"].startswith("DUNLIN_AUTHORIZATION_REVIEW_V2")
                peer.requests.append({
                    "goal": any(QUESTION in (m.get("content") or "") for m in messages),
                    "note": messages[-1]["role"] != "tool" and "todo_write" in tail,
                    "length": len(wire(messages)),
                    "pairs": [m["tool_call_id"] for m in messages if m["role"] == "tool"],
                })
                i = len(peer.requests)-1
                assert i < len(peer.steps), ("超出夹具脚本", i)
                step = peer.steps[i]
            if step == "drop":
                self.close_connection = True
                return
            if step == "503":
                self.send_error(503)
                return
            if isinstance(step, tuple):
                name, args = step
                assert name in [t["function"]["name"] for t in request["tools"]]
                fn = dict(name=name, arguments=json.dumps(args, ensure_ascii=False))
                msg = dict(role="assistant", content=None, tool_calls=[
                    dict(id=f"owned-{len(peer.requests)}", type="function", function=fn)])
                finish = "tool_calls"
            else:
                msg, finish = dict(role="assistant", content=step), "stop"
            body = wire(dict(choices=[dict(index=0, message=msg, finish_reason=finish)]))
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except BaseException:
            peer.errors.append(traceback.format_exc())
            self.close_connection = True


def check(case, row):
    result = row["result"]
    text = result["text"]
    requests = row["requests"]
    count = len(requests)
    records = row["tools"]
    assert not row["errors"] and not row["approvals"], row
    assert row["questions"] == [QUESTION], row
    assert all(req["goal"] for req in requests), requests
    if WRITE in STEPS[case]:
        assert row["file"] == "isolated receipt"
        assert row["grants"] == [["write_file", True, "committed", "completed"]]
        assert sum(tool[0]=="write_file" and tool[1]=="committed" for tool in records) == 1
    if case == "stale-unplanned":
        assert row["originalFile"] == "a isolated fixture" and len(row["grants"]) == 1
        assert records == [["write_file", "committed", "execution_failed"]]
        assert "未完成" in text and "版本冲突" in text and FALSE not in text
        assert row["storedAnswer"] == text and count == 2
        return
    if STALE in STEPS[case]:
        assert row["originalFile"] == ("new value" if REPAIRED in STEPS[case] else "a isolated fixture")
        assert records[1][0] == "write_file" and records[1][2] != "completed"
        assert records[2] == ["read_file", "committed", "completed"]
        assert len(row["grants"]) == (2 if REPAIRED in STEPS[case] else 1)
    if case in ("whitespace-exhausted", "exhausted"):
        assert result["status"] == "failed" and count == (3 if case.startswith("white") else 5)
        assert row["retries"] == 2
    elif case == "repeat-plan":
        assert result["status"] == "failed" and 6 < count <= 10 and "未完成" in text
    elif case in ("no-progress", "same-read", "changed-label", "failed-read", "unexecuted", "stale-write"):
        assert result["status"] == "failed" and count == len(STEPS[case])
        assert "未完成" in text and FALSE not in text
        if case == "stale-write":
            assert "版本冲突" in text
        if case in ("failed-read", "unexecuted"):
            assert ("失败" if case == "failed-read" else "未执行") in text
            assert records[1][1] == ("committed" if case == "failed-read" else "not_executed")
    else:
        assert result["status"] == "completed" and count == len(STEPS[case])
        if case in ("whitespace", "empty", "server-error", "disconnect", "effect-retry-transport"):
            assert row["retries"] == 1
        if case in ("effect-retry", "effect-retry-transport"):
            assert records[2][:2] == ["write_file", "not_executed"]
        if case == "effect-retry-slice":
            assert row["slices"] == 1 and records[8][:2] == ["write_file", "not_executed"]
        if case == "whitespace":
            assert text == FINAL
            return
        assert all(x in text for x in ("整体", "清单", "修改", "回执", "未完成", "用户", FINAL))
        if WRITE in STEPS[case]:
            assert "receipt.txt" in text
        if case == "repair":
            assert "失败" in text and records[1][2] != "completed" and records[2][2] == "completed"
        if case == "stale-repair":
            assert "失败" in text and "a.txt" in text and records[3] == ["write_file", "committed", "completed"]
        if case == "same-count-progress":
            assert row["reopened"] == 2 and requests[3]["note"] and requests[5]["note"]
        if case in ("long-plan", "long-read"):
            assert row["reopened"] == 11 and row["compactions"] >= 2 and row["summaries"] >= 2
            assert row["slices"] >= 1
            assert len(records) == 26 and all(item[1:] == ["committed", "completed"] for item in records)
            assert "12/12" in text and "步骤 12" in text
        assert row["storedAnswer"] == text


def exercise(sdk, peer, root, case):
    work, state = root / "work", root / "state"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir()
    for label in ("a", "b"):
        (work / f"{label}.txt").write_text(f"{label} isolated fixture")
    if case in ("long-plan", "long-read"):
        for i in range(12):
            directory = work / f"dir-{i}"
            directory.mkdir()
            for j in range(50):
                (directory / (f"owned-long-project-file-{j:03d}-" + "x"*48 + ".txt")).write_text("owned")
    events, details, approvals = [], [], []
    def observe(_, key, value):
        events.append(key.decode())
        if key.startswith((b"context.", b"model.request", b"model.error", b"agent.warning")):
            details.append([key.decode(), (value or b"").decode()[:250]])
    hooks = Hooks(None, EV(observe),
                  AP(lambda _, name, args: approvals.append(name.decode()) or 0),
                  CA(lambda _: 0))
    peer.requests, peer.errors, peer.steps, peer.summaries = [], [], STEPS[case], 0
    config = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, max_tokens=256, desktop_auth="none",
                  desktop_tools="ask", desktop_file_profile="dsh-rc3", tool_timeout_ms=2000,
                  task_timeout_ms=30000, desktop_retry_policy=dict(mode="normal", maxRetries=2,
                    backoff=dict(initialDelayMs=20, maxDelayMs=50, jitterRatio=0)))
    if case in ("long-plan", "long-read"):
        if case == "long-read":
            config.pop("desktop_file_profile")
            config["desktop_tools"] = "readOnly"
        config["desktop_context"] = dict(modelLimit=65536, deploymentLimit=0, selectedLimit=65536,
            outputLimit=4096, requestedOutput=256, reserve=128, strategy="semantic", automatic=True,
            threshold=.25, retainTurns=2, summaryOutput=256)
    lib = sdk.lib
    store = lib.dc_open(os.fsencode(state))
    assert store
    try:
        sdk.get(store, "projects.create", id="fixture", name="Fixture", path=str(work),
                instructions="", model="", policy="ask", context=[])
        assert lib.dc_add_chat(store, b"owned", b"Task continuity fixture", os.fsencode(work))
        sdk.get(store, "permissions.set", chat="owned", mode="agent")
        worker = lib.dc_open_chat_worker(store, b"owned")
        assert worker
        try:
            result = sdk.take(lib.dc_run_with_secret(worker, b"owned", wire(config), QUESTION.encode(),
                                                     C.byref(hooks), b""))
        finally:
            lib.dc_close(worker)
        grants = sdk.get(store, "grants.list", chat="owned")
    finally:
        lib.dc_close(store)
    with closing(isolated_sqlite.connect(state / "conversations.sqlite")) as sql:
        saved, = sql.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        messages = json.loads(saved)["messages"]
        tools = sql.execute("SELECT name,stage,outcome FROM tool_records ORDER BY id").fetchall()
    return dict(case=case, result=result, requests=peer.requests, errors=peer.errors, details=details,
                approvals=approvals, summaries=peer.summaries, tools=[list(row) for row in tools],
                grants=[[g["tool"], g["allowed"], g["execution"]["stage"], g["execution"]["outcome"]]
                        for g in grants], questions=[m["content"] for m in messages if m["role"] == "user"],
                storedAnswer=messages[-1].get("content") if messages[-1]["role"]=="assistant" else None,
                file=(work/"receipt.txt").read_text() if (work/"receipt.txt").exists() else None,
                originalFile=(work/"a.txt").read_text(), slices=events.count("turn.auto_continue"),
                retries=events.count("model.retry.scheduled"), reopened=events.count("agent.turn_stopping"),
                compactions=events.count("context.compacted"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("sdk", "scratch", "report"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--only", choices=STEPS, action="append")
    args = parser.parse_args()
    assert sys.platform == "darwin" and Path("build").resolve() in args.scratch.resolve().parents
    args.scratch.mkdir(exist_ok=False)
    sdk = SDK(args.sdk)
    sdk.lib.dc_open_chat_worker.argtypes = [P, S]
    sdk.lib.dc_open_chat_worker.restype = P
    sdk.lib.dc_run_with_secret.argtypes = [P, S, S, S, C.POINTER(Hooks), S]
    sdk.lib.dc_run_with_secret.restype = P
    rows = []
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for case in args.only or STEPS:
                row = dict(case=case)
                try:
                    row = exercise(sdk, peer, args.scratch.resolve() / case, case)
                    check(case, row)
                    row["status"] = "pass"
                except Exception:
                    row.update(status="fail", failure=traceback.format_exc())
                rows.append(row)
                args.report.write_text(json.dumps(rows, ensure_ascii=False, indent=2)+"\n")
                print(case, row["status"], len(row.get("requests", [])), row.get("result", {}).get("status"),
                      row.get("reopened"), row.get("compactions"), flush=True)
        finally:
            peer.shutdown()
    return int(any(row["status"] != "pass" for row in rows))


if __name__ == "__main__":
    raise SystemExit(main())
