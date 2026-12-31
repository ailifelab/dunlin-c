"""在单独的 macOS 进程中运行一轮，只使用本机回环模型和临时文件。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import threading
import time
import traceback

TESTS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TESTS / "q22-timeout"), str(TESTS)]
from observe import Meter
import desktop_context_summary_timeout as fixture
from desktop_provider_context_recovery import receipt_reader
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks


def stamp(peer):
    return round((time.monotonic() - peer.started) * 1000000)


class Server(fixture.ThreadServer):
    # 必须等所有请求线程退出后才读取统计，防止延迟异常逃过断言。
    daemon_threads = False

    def handle_error(self, request, address):
        self.errors.append(traceback.format_exc())


class Peer(fixture.TimeoutPeer):
    def response(self, request, size):
        peer = self.server
        response = super().response(request, size)
        if peer.cancel_during_sync and len(peer.requests) == 3:
            # 仅设置取消信号。由宿主轮询接收，另用 CSV 核实发信时确在阻塞中。
            peer.timer = threading.Timer(.5, lambda: peer.signal.append(stamp(peer)))
            peer.timer.start()
        return response

    def do_POST(self):
        peer = self.server
        if not (peer.hold_main and len(peer.requests) == 4):
            return super().do_POST()
        # 四次回读已结束。第五次主请求只接收，不发送首字节，不再产生工具调用。
        try:
            assert self.path == "/v1/chat/completions"
            assert self.headers["Authorization"] == "Bearer " + fixture.SECRET.decode()
            body = self.rfile.read(int(self.headers["Content-Length"]))
            request = json.loads(body)
            assert request["stream"] is True and not fixture.checkpoint_request(request)
            with peer.record_lock:
                peer.arrivals.append(round(stamp(peer) / 1000))
                peer.requests.append({})
                _, stage, _ = self.response(dict(request, stream=False), len(body))
                assert stage == "overflow"
                peer.requests[-1] = dict(phase="main-stall", status=None, bytes=len(body),
                                         stream=True, usage=None)
            peer.stalled.set()
            assert peer.release.wait(12)
        except Exception:
            peer.errors.append(traceback.format_exc())


def view(sdk, state, op, **kw):
    fn = sdk.lib.dc_read_trajectory if op.startswith("trace.") else sdk.lib.dc_read_view
    reply = sdk.take(fn(os.fsencode(state), fixture.wire(dict(op=op, chat="owned", **kw))))
    assert reply["ok"], reply
    return reply["data"]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def snapshot(sdk, state, messages, peer, work):
    # 先关闭写连接，避免不同 SQLite 版本在同一进程内释放彼此的锁。
    with receipt_reader(state) as db:
        raw, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        runs = db.execute("SELECT id,status FROM run_records WHERE chat='owned'").fetchall()
        rows = db.execute("""SELECT run,call_id,name,arguments,stage,outcome,result,result_sequence
                             FROM tool_records WHERE chat='owned' ORDER BY id""").fetchall()
        grants, = db.execute("SELECT count(*) FROM grant_records").fetchone()
    saved = json.loads(raw)
    outcomes = view(sdk, state, "chat.outcomes")
    segment, = view(sdk, state, "trace.segments")["items"]
    exported = view(sdk, state, "trace.export", segment=segment["id"])
    assert not exported["more"]
    events = sorted(exported["items"], key=lambda e: e["id"])
    public = []
    for msg in messages:
        public.append({k: msg[k] for k in ("role", "sequence", "sourceHash")})
        if msg["role"] != "tool":
            public[-1]["content"] = msg["content"]
    records = []
    for run, call, name, args, stage, outcome, result, seq in rows:
        records.append(dict(run=run, call=call, name=name, args=json.loads(args), stage=stage,
                            outcome=outcome, resultSHA256=sha(result.encode()) if result else None,
                            sequence=seq, preview=(result or "")[:100] if outcome != "completed" else None))
    data = dict(runs=runs, grants=grants, records=records, stateSHA256=sha(raw.encode()),
                active=saved.get("active"), detail=saved.get("detail"), outcomes=outcomes, messages=public,
                traceSHA256=sha(fixture.wire(events)), segmentStatus=segment["status"], usage=segment.get("usage"),
                httpCount=len(peer.requests), atimes={k: (work/k).stat().st_atime_ns for k in fixture.FILES})
    return data, (saved, rows, events, messages)


def drive(meter, root, out, spec):
    sdk = meter.sdk
    sdk.lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
    sdk.lib.dc_read_view.restype = C.c_void_p
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    for path, text in fixture.FILES.items():
        item = work / path
        item.write_text(text)
        # 初始访问时间回拨，独立佐证工具确实访问了文件。最后才由夹具读回。
        os.utime(item, ns=(1000000000, item.stat().st_mtime_ns))
        item.chmod(0o444)
    stage = spec["stage"]
    meter.dll.q22_reset(stage, 0, 2000 if stage >= 0 else 0)
    log = dict(spec=spec, events=[], approvals=[], errors=[], cancelSignal=[], cancelledAt=[], snapshots=[])
    with Server(("127.0.0.1", 0), Peer) as peer:
        peer.mode, peer.requests, peer.errors = "recover", [], log["errors"]
        peer.summarized_facts, peer.full_receipts, peer.covered = set(), [], {}
        peer.arrivals = []
        peer.release, peer.stalled = threading.Event(), threading.Event()
        peer.hold_main = spec["mode"] == "main"
        peer.cancel_during_sync = spec["mode"] == "cancel-sync"
        peer.signal, peer.timer = log["cancelSignal"], None
        if not hasattr(peer, "record_lock"):
            peer.record_lock = threading.Lock()
        worker = threading.Thread(target=peer.serve_forever, args=(.025,))
        worker.start()
        try:
            @EVENT
            def event(_, name, value):
                try:
                    key = name.decode()
                    row = dict(us=stamp(peer), kind=key)
                    if key in ("tool.pre_execute", "tool.start", "tool.post_execute", "tool.finalized",
                               "tool.result", "delta"):
                        row["value"] = value.decode()
                    if key in ("context.model.metrics", "context.model.end", "model.metrics", "model.request.end"):
                        row["value"] = json.loads(value)
                    log["events"].append(row)
                    if stage == 40 and name == b"turn.start":
                        meter.dll.q22_mark(40)
                    if stage == 44 and name == b"tool.post_execute" and value == b"owned-read-4":
                        meter.dll.q22_mark(44)
                except Exception:
                    peer.errors.append(traceback.format_exc())

            @CANCEL
            def cancel(_):
                if peer.signal or (spec["mode"] == "cancel" and peer.stalled.is_set()):
                    if not log["cancelledAt"]:
                        log["cancelledAt"].append(stamp(peer))
                    return 1
                return 0

            hooks = Hooks(None, event, APPROVE(lambda _, name, args: log["approvals"].append(name.decode()) or 0),
                          cancel)
            cfg = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                       protocol="chat", stream=True, desktop_tools="readOnly", max_tokens=128,
                       system_prompt=fixture.SYSTEM, enable_thinking=False, timeout_ms=spec["request"])
            if spec["task"] is not None:
                cfg["task_timeout_ms"] = spec["task"]
            log["config"] = cfg
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store, b"owned", b"Owned stream timeout", os.fsencode(work))
                config = fixture.wire(cfg)
                peer.started = time.monotonic()
                log["result"] = sdk.take(sdk.lib.dc_run_with_secret(
                    store, b"owned", config, fixture.PROMPT.encode(), C.byref(hooks), fixture.SECRET))
                log["elapsedUs"] = stamp(peer)
                peer.release.set()
                log["requests"], log["arrivalsMs"] = peer.requests, peer.arrivals
                log["covered"] = peer.covered
                messages = sdk.take(sdk.lib.dc_messages(store, b"owned"))
            finally:
                sdk.lib.dc_close(store)
            data, raw = snapshot(sdk, state, messages, peer, work)
            log["snapshots"].append(data)
            for _ in range(2):
                reopened = sdk.lib.dc_open(os.fsencode(state))
                assert reopened
                try:
                    messages = sdk.take(sdk.lib.dc_messages(reopened, b"owned"))
                finally:
                    sdk.lib.dc_close(reopened)
                after, _ = snapshot(sdk, state, messages, peer, work)
                log["snapshots"].append(after)
            log["atimesAfterClose"] = {k: (work/k).stat().st_atime_ns for k in fixture.FILES}
            log["filesUnchanged"] = {p.name: p.read_text() for p in work.iterdir()} == fixture.FILES
            log["wireReceipts"] = [(k, sha(v.encode())) for k, v in peer.full_receipts]
            log["trace"] = [
                dict(kind=e["kind"], attempt=e.get("attempt"), body=e["body"] if e["kind"] in (
                    "model.metrics", "model.request.end", "context.model.metrics", "context.model.end",
                    "context.summary.grounding") else None) for e in raw[2]]
            return log, raw
        finally:
            peer.release.set()
            peer.shutdown()
            worker.join()
            peer.server_close()
            if peer.timer:
                peer.timer.join()
            meter.dump(out / "storage.csv")
            (out / "observed.json").write_text(json.dumps(log, ensure_ascii=False, indent=2) + "\n")
