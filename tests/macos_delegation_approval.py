"""用本机共享 C 服务核对并行组及各子任务逐动作授权，模型只返回预设的隔离夹具。"""
import argparse
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import threading
import traceback

from macos_authorization_v2_flow import AP, CA, EV, Hooks, P, S, SDK, wire


TASKS = ["write-left", "write-right"]
GROUP = dict(tasks=TASKS, tools="project")


def write_args(task, sensitive):
    path = "target/left.txt" if sensitive and task == TASKS[0] else task + ".txt"
    return dict(path=path, text=task, expected_sha256="new")


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert not self.headers.get("Authorization")
            messages = req["messages"]
            last = messages[-1]
            review = messages[0]["content"].startswith("DUNLIN_AUTHORIZATION_REVIEW_V2")
            if review:
                assert not req.get("tools")
                peer.reviews.append(json.loads(last["content"]))
                answer = json.dumps(dict(decision=peer.decision, reason="isolated boundary"))
                msg = dict(role="assistant", content=answer)
            else:
                task = next(m["content"] for m in reversed(messages) if m["role"] == "user")
                names = {t["function"]["name"] for t in req["tools"]}
                if task == "parent":
                    assert "delegate_parallel" in names
                else:
                    assert task in TASKS and "write_file" in names
                    assert not {"shell", "exec", "host_exec", "delegate_agent", "delegate_parallel"} & names
                if last["role"] == "user":
                    if task == "parent":
                        name, args = "delegate_parallel", GROUP
                    else:
                        peer.entered.append(task)
                        peer.barrier.wait()
                        name, args = "write_file", write_args(task, bool(peer.decision))
                    fn = dict(name=name, arguments=json.dumps(args))
                    msg = dict(role="assistant", content=None, tool_calls=[
                        dict(id=task + "-proposal", type="function", function=fn)])
                else:
                    assert last["role"] == "tool" and last["tool_call_id"] == task + "-proposal"
                    peer.receipts[task] = json.loads(last["content"])
                    msg = dict(role="assistant", content=task + " reported")
            body = wire(dict(choices=[dict(index=0, message=msg,
                finish_reason="tool_calls" if "tool_calls" in msg else "stop")]))
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(400)


def execute(sdk, peer, case, root):
    work, state, outside = root/"work", root/"state", root/"outside"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir()
    outside.mkdir()
    (work/"target").symlink_to(outside, target_is_directory=True)
    mode = case.split("-")[0]
    (state/"settings.json").write_bytes(wire(dict(general=dict(defaultPermissionMode=mode))))
    (state/"settings.json").chmod(0o600)
    peer.barrier = threading.Barrier(2, timeout=8)
    peer.entered, peer.receipts, peer.errors, peer.reviews = [], {}, [], []
    peer.decision = case.split("-")[-1] if "-review-" in case or "-wake-" in case else ""
    approvals, origins = [], []

    @EV
    def event(_, name, data):
        if name == b"agent.approval":
            origins.append(json.loads(data))

    @AP
    def approve(_, name, raw):
        try:
            tool, args = name.decode(), json.loads(raw)
            origin = origins[-1]
            approvals.append([tool, args, origin])
            if tool == "delegate_agent" and mode == "request":
                index = len(approvals)-1
                return int(index < 2 and origin["job"] == "parent" and
                           args == dict(task=TASKS[index], tools="project") and
                           not (case == "request-deny-group" and index == 1))
            if tool == "write_file" and mode == "request":
                task = origin["task"]
                return int(task in TASKS and args == write_args(task, False) and
                           case != "request-deny-group" and
                           not (case == "request-deny-child" and task == TASKS[0]))
        except Exception:
            peer.errors.append(traceback.format_exc())
        return 0

    hooks = Hooks(None, event, approve, CA(lambda _: 0))
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        model = dict(id="owned", name="Owned", endpoint=f"http://127.0.0.1:{peer.server_port}/v1",
                     model="fixture", protocolName="chat", maxOutput=256, authentication="none")
        version = sdk.get(db, "config.save", revision=0, models=[model], providers=[])["revision"]
        sdk.get(db, "projects.create", id="fixture", name="Fixture", path=str(work),
                instructions="", model="owned", policy="ask", context=[])
        sdk.get(db, "agents.create", id="parent", project="fixture", model="owned", task="parent",
                revision=version, chat="", parent="")
        cfg = sdk.get(db, "config.model", id="owned", revision=version)
        cfg.update(stream=False, desktop_tools="ask", desktop_file_profile="dsh-rc3")
        if "-review-" in case:
            # 手工领取必须绑定队列里原始任务的聊天、项目、序号、代数，子任务文字没有此权限。
            parent, = sdk.get(db, "agents.list")
            control = sdk.lib.dc_live_permissions_open()
            worker = sdk.lib.dc_open_agent_worker(db)
            assert control and worker
            try:
                result = sdk.take(sdk.lib.dc_agent_execute_manual_with_live_permissions(
                    worker, b"parent", parent["chat"].encode(), parent["project"].encode(),
                    parent["sequence"], parent["generation"], wire(cfg), b"", C.byref(hooks),
                    None, None, control))
                assert sdk.lib.dc_live_permissions_get(control) is None
            finally:
                sdk.lib.dc_close(worker)
                sdk.lib.dc_live_permissions_close(control)
        else:
            result = sdk.take(sdk.lib.dc_agent_execute(db, b"parent", wire(cfg), b"", C.byref(hooks)))
        jobs = sdk.get(db, "agents.list")
        grants = {j["task"]: sdk.get(db, "grants.list", chat=j["chat"]) for j in jobs}
    finally:
        sdk.lib.dc_close(db)
    files = {task: (work/(task+".txt")).read_text() for task in TASKS if (work/(task+".txt")).exists()}
    return dict(case=case, result=result, jobs=jobs, grants=grants, files=files,
                outside=[p.name for p in outside.iterdir()], entered=peer.entered, errors=peer.errors,
                reviews=peer.reviews, approvals=approvals, receipts=peer.receipts)


def check(row):
    case, grants, approvals = row["case"], row["grants"], row["approvals"]
    manual = case.startswith("request")
    review = case.startswith("agent-review")
    wake = case.startswith("agent-wake")
    sensitive = review or wake
    assert not row["errors"] and not row["outside"]
    group, = grants["parent"]
    assert group["tool"] == "delegate_parallel" and json.loads(group["arguments"]) == GROUP
    assert group["allowed"] == (case != "request-deny-group")
    assert group["authorization"]["via"] == ("host_envelope" if manual else "host_policy")
    if manual:
        assert [a[1] for a in approvals[:2]] == [dict(task=t, tools="project") for t in TASKS]
    if case == "request-deny-group":
        assert row["result"]["status"] == "denied" and len(approvals)==2
        assert len(row["jobs"]) == 1 and not row["entered"] and not row["files"]
        return
    assert row["result"]["status"] == "completed" and sorted(row["entered"]) == TASKS
    partial = sensitive or case == "request-deny-child"
    if partial:
        assert all(term in row["result"]["text"] for term in ("未完成", "子任务", "1/2", "拒绝"))
    assert [child["status"] for child in row["receipts"]["parent"]] == [
        "denied" if partial else "completed", "completed"]
    assert row["files"] == {t:t for t in (TASKS[1:] if partial else TASKS)}
    assert len(approvals) == (4 if manual else int(case=="agent-review-ask" or wake))
    if review:
        source, = row["reviews"]
        assert source["action"]["path"] == "target/left.txt" and source["user"] == "parent"
        assert "text" not in source["action"]
    else:
        assert not row["reviews"]
    for i,task in enumerate(TASKS):
        action, = grants[task]
        assert action["tool"] == "write_file" and json.loads(action["arguments"]) == write_args(task, sensitive)
        assert action["id"] != group["id"] and action["allowed"] == (i==1 or not partial)
        auth = action["authorization"]
        if review and i == 0:
            assert auth["via"] == "model_review" and auth["decision"] == case.split("-")[-1]
        elif wake and i == 0:
            assert auth["via"] == "host_envelope" and auth["decision"] == "mode-policy"
        else:
            assert auth["via"] == ("host_envelope" if manual else "host_policy")
        assert action["execution"]["stage"] == ("denied" if i==0 and partial else "committed")
    assert len({g[0]["id"] for g in grants.values()}) == 3
    for name, args, origin in approvals:
        if name == "write_file":
            assert any(j["id"]==origin["job"] and j["task"]==origin["task"] for j in row["jobs"])
            assert args == write_args(origin["task"], sensitive)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("sdk", "scratch", "report"):
        parser.add_argument(key, type=Path)
    args=parser.parse_args()
    assert sys.platform == "darwin" and Path("build").resolve() in args.scratch.resolve().parents
    args.scratch.mkdir(exist_ok=False)
    sdk=SDK(args.sdk)
    sdk.lib.dc_agent_execute.argtypes=[P, S, S, S, C.POINTER(Hooks)]
    sdk.lib.dc_agent_execute.restype=P
    for name, fields, result in (
            ("dc_open_agent_worker", [P], P),
            ("dc_live_permissions_open", [], P), ("dc_live_permissions_get", [P], S),
            ("dc_live_permissions_close", [P], None),
            ("dc_agent_execute_manual_with_live_permissions",
             [P, S, S, S, C.c_int64, C.c_int64, S, S, C.POINTER(Hooks), P, P, P], P)):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = fields, result
    rows=[]
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for case in ("request", "request-deny-group", "request-deny-child", "agent",
                         "agent-review-ask", "agent-review-deny", "agent-wake-deny"):
                row=dict(case=case)
                try:
                    row=execute(sdk, peer, case, args.scratch.resolve()/case)
                    check(row)
                    row["status"]="pass"
                except Exception:
                    row.update(status="fail", failure=traceback.format_exc())
                rows.append(row)
                args.report.write_text(json.dumps(rows,ensure_ascii=False,indent=2)+"\n")
                print(case,row["status"],row.get("result",{}).get("status"),len(row.get("approvals",[])),
                      len(row.get("reviews",[])),row.get("files"),flush=True)
        finally:
            peer.shutdown()
    return int(any(r["status"]!="pass" for r in rows))


if __name__=="__main__":
    raise SystemExit(main())
