"""通过真实本机收件箱操作持锁宿主。只适用于包含协作接线的新 SDK。"""
from contextlib import contextmanager
import ctypes as C
import os
from pathlib import Path
import runpy
import tempfile
import threading

common = runpy.run_path(str(Path(__file__).with_name("cli_desktop_collab.py")))
sdk, Store, isolate, peer, take, encode = (common[k] for k in ("sdk", "Store", "isolate", "peer", "take", "encode"))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_native_service_open_modes", [S, I, I], P), ("dc_native_service_close", [P], None),
    ("dc_native_service_set_inbox", [P, P, P], I), ("dc_native_service_catalog", [P, S, I], I),
    ("dc_desktop_command_inbox", [P, I, S], P), ("dc_open_agent_worker", [P], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


@contextmanager
def held(server, operation):
    results = []
    server.entered.clear()
    server.release.clear()
    worker = threading.Thread(target=lambda: results.append(take(operation())))
    worker.start()
    try:
        assert server.entered.wait(10), results
        yield results
    finally:
        server.release.set()
        worker.join(12)
        assert not worker.is_alive()


@contextmanager
def owner(store):
    with store.writer() as db:
        service = sdk.dc_native_service_open_modes(os.fsencode(store.root), 0, 1)
        assert service
        try:
            assert sdk.dc_native_service_set_inbox(service, db, sdk.dc_desktop_command_inbox)
            assert sdk.dc_native_service_catalog(service, encode(dict(models=[], projects=[])), 1)
            yield db
        finally:
            sdk.dc_native_service_close(service)


def live_mail(s):
    s.tty("team-join", "project", "sender")
    s.tty("team-join", "project", "receiver")
    with owner(s) as db:
        assert sdk.dc_add_chat(db, b"unjoined", b"Other", os.fsencode(s.work))
        # 对服务本身也发出不合法的请求，独立于 CLI 参数检查。
        sample = dict(op="collab.send", id="m", project="project", sender="sender", receiver="receiver",
                      target="next-step", text="STATIC_FIXTURE_MAIL")
        wrong = os.open(s.base, os.O_RDONLY)
        right = os.open(s.root, os.O_RDONLY)
        try:
            assert not sdk.dc_desktop_command_inbox(db, wrong, encode(sample))
            for fields in (dict(op="agents.send"), dict(op="collab.any"), dict(approval="yes"),
                           dict(target="now"), dict(receiver="foreign"), dict(receiver="unjoined"),
                           dict(sender="unjoined"), dict(text="x\0y"),
                           dict(text="x" * 16385), dict(op="collab.send\0suffix"), dict(id=1)):
                raw = sdk.dc_desktop_command_inbox(db, right, encode(dict(sample, **fields)))
                assert not raw or not take(raw)["ok"], fields.keys()
        finally:
            os.close(wrong)
            os.close(right)
        assert s.call("team-messages", "project")["messages"] == []
        send = ("--stdin", "team-send", "project", "sender", "receiver", "online", "next-turn")
        msg = s.call(*send, body="live-mail")["message"]
        assert s.call(*send, body="live-mail")["message"] == msg
        assert msg["state"] == "pending" and msg["target"] == "next-turn"
        args = ("project", "sender", "receiver", str(msg["id"]))
        changed = s.call("--stdin", "team-edit", *args, msg["payloadSha256"], body="revised")["message"]
        s.call("--stdin", "team-edit", *args, msg["payloadSha256"], body="stale", code=69)
        assert s.tty("team-withdraw", *args, changed["payloadSha256"])["message"]["state"] == "discarded"
        assert s.request(db, "agents.messages", project="project")[0]["text"] == "revised"
        s.enqueue("agent-create", "wrong-owner", "project", "m", code=69)
    assert not (s.root / "command-server.json").exists()
    print("PASS held writer, exact online mail/edit/retry/withdraw, wrong root, malformed and foreign request refusal", flush=True)


def live_fork(s, server):
    workspace = s.base / "ordinary"
    workspace.mkdir(mode=0o700)
    with owner(s) as db:
        assert sdk.dc_add_chat(db, b"source", b"Source", os.fsencode(workspace))
        s.request(db, "chats.update", id="source", field="model", value="m")

        def turn(text):
            return sdk.dc_run_with_secret(db, b"source", encode(s.settings), text, None, b"")

        assert take(turn(b"committed-before-fork"))["status"] == "completed"
        prefix = take(sdk.dc_messages(db, b"source"))
        s.enqueue("agent-fork-live", "idle", "source", "m", body="not-live", code=69)
        with held(server, lambda: turn(b"pause-at-model")) as results:
            fork = s.enqueue("agent-fork-live", "live", "source", "m", body="fork-in-progress")["job"]
            assert fork["state"] == "queued" and fork["ordinary"] and fork["policy"] == "noTools"
            assert fork["forkSource"] == "source" and fork["chat"] == "agent-live" and not results
            s.enqueue("agent-fork-live", "live", "source", "m", body="duplicate", code=69)
            s.enqueue("agent-fork-live", "wrong", "sender", "m", body="bad-scope", code=69)
        assert [r["status"] for r in results] == ["completed"]
        copied = take(sdk.dc_messages(db, b"agent-live"))
        # 模型名按当前会话的运行快照投影。新分支尚无本地运行，不能冒用源会话的模型标签。
        assert len(copied) == len(prefix) == 2 and "modelName" not in copied[1]
        assert prefix == [copied[0], dict(copied[1], modelName="wire")]
        assert [(row["role"], row["content"]) for row in copied] == [
            ("user", "committed-before-fork"), ("assistant", "PRIVATE_REPLY")]
        assert all(row["sourceHash"] == common["digest"](row["content"]) for row in copied)
    assert s.tty("--revision", "1", "agent-run", "live")["jobs"][0]["state"] == "succeeded"
    assert common["users"](server.calls[-1]) == ["committed-before-fork", "fork-in-progress"]
    assert not server.calls[-1].get("tools")
    print("PASS active ordinary fork through local owner, committed history only, no tools and no implicit dispatch", flush=True)


def live_interrupt(s, server):
    s.enqueue("agent-create", "working", "project", "m", body="pause-at-model")
    s.enqueue("agent-create", "child", "project", "m", "working", body="must-stay")
    with owner(s) as db:
        worker = sdk.dc_open_agent_worker(db)
        assert worker
        try:
            def task():
                return sdk.dc_agent_execute(worker, b"working", encode(s.settings), b"", None)

            with held(server, task) as results:
                job = s.call("agent-show", "working")["job"]
                assert job["state"] == "running" and job["generation"] > 0
                generation = str(job["generation"])
                s.tty("agent-interrupt", "working", str(job["generation"] + 1), "project", code=69)
                s.tty("agent-interrupt", "working", generation, "other", code=69)
                s.tty("agent-interrupt", "working", generation, "project", answer=b"n\n", code=1)
                assert not results and not s.call("agent-show", "working")["job"]["interruptPending"]
                receipt = s.tty("agent-interrupt", "working", generation, "project")
                assert receipt["accepted"] and receipt["generation"] == job["generation"]
                assert receipt["id"] == "working"
            assert [r["status"] for r in results] == ["cancelled"]
            assert s.call("agent-show", "working")["job"]["state"] == "cancelled"
            assert s.call("agent-show", "child")["job"]["state"] == "queued"
            s.tty("agent-interrupt", "working", generation, "project", code=69)
        finally:
            sdk.dc_close(worker)
    print("PASS interrupt one running generation only, stale and foreign rejection, descendant still queued", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="q21-live-") as path:
        base = Path(path)
        isolate(base)
        with peer() as server:
            store = Store(base, server.server_port)
            live_mail(store)
            live_fork(store, server)
            live_interrupt(store, server)
