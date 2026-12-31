"""单进程只执行一个场景。显式限时调用原脚本，缺省对照单独构造同形请求。"""
import ctypes as C
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import threading
import time
import traceback

from original import LIBS, ROOT, OUT, save

sys.path[:0] = [str(ROOT / "tests"), str(ROOT / "tests/q22-deadline")]
import desktop_context_summary_timeout as ctx
import desktop_chat_aux_summary as aux
from desktop_provider_context_recovery import receipt_reader
from drive import snapshot, sha


def clock_ns():
    # macOS 的 Python monotonic 与 C CLOCK_MONOTONIC 可有不同零点，跨进程统一用后者。
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC)


def locker(path):
    # 独立进程使用真实写事务。只占用当前夹具的 WAL 写锁，不写聊天和授权记录。
    import sqlite3
    print("ready", flush=True)
    if sys.stdin.readline().strip() != "hold":
        return
    with sqlite3.connect(path, timeout=0, isolation_level=None) as db:
        assert db.execute("PRAGMA journal_mode").fetchone() == ("wal",)
        db.execute("BEGIN IMMEDIATE")
        print("acquired", clock_ns(), flush=True)
        time.sleep(2)
        db.execute("ROLLBACK")
        print("released", clock_ns(), flush=True)
    db.close()


def pressure():
    # 单一私有数据库，最多每秒 50 次小提交，限制写入总量。绝不锁产品数据库。
    import sqlite3
    db = sqlite3.connect("load.sqlite", isolation_level=None)
    assert db.execute("PRAGMA journal_mode=WAL").fetchone() == ("wal",)
    db.execute("PRAGMA synchronous=FULL")
    db.execute("CREATE TABLE samples(n INTEGER, data BLOB)")
    print("ready", flush=True)
    durations = []
    if sys.stdin.readline().strip() == "start":
        for i in range(600):
            before = clock_ns()
            db.execute("INSERT INTO samples VALUES(?, zeroblob(1024))", (i,))
            durations.append([before, clock_ns()])
            if select.select([sys.stdin], [], [], .02)[0]:
                break
    db.close()
    print(json.dumps(durations))


class Closed(Exception):
    pass


class Trial:
    def __init__(self, output, probe, lib, fixture, fault, policy):
        self.dest = output
        self.fault = fault
        self.explicit = policy == "limited"
        self.context = fixture == "context"
        self.target = 3 if self.context else 1
        self.case = "task" if self.context else "task-deadline"
        self.state = Path.cwd() / self.case / "state"
        self.work = self.state.parent / "work"
        self.log = dict(fixture=fixture, policy=policy, target=self.target, fault=fault, injected=[],
                        handlers=[], errors=[], heartbeats=[])
        self.done = threading.Event()
        self.handlers = []
        self.peer = self.writer = self.starver = None
        self.dll = C.CDLL(probe)
        self.holder = C.PyDLL(probe).q23_starve
        self.holder.argtypes, self.holder.restype = [], None
        p, s, i, u = C.c_void_p, C.c_char_p, C.c_int, C.c_uint64
        for name, args, ret in (
            ("q23_now", [], u), ("q23_origin", [], u), ("q23_init", [i, i, i], None),
            ("q22_mark", [i], None), ("q23_begin", [], None), ("q23_finish", [s], None),
            ("q23_wait_for_signal", [], i), ("q23_run", [p, p, s, s, s, p, s], p),
        ):
            fn = getattr(self.dll, name)
            fn.argtypes, fn.restype = args, ret
        self.dll.q23_init(self.target, 2000 if fault == "sync" else 0, 2 if fault == "input" else fault == "callback")
        self.sdk = ctx.SDK(lib)
        for name in ("dc_read_trajectory", "dc_read_view"):
            fn = getattr(self.sdk.lib, name)
            fn.argtypes, fn.restype = [s, s], p
        self.real = self.sdk.lib.dc_run_with_secret
        self.real.argtypes, self.real.restype = [p, s, s, s, p, s], p
        self.sdk.lib.dc_run_with_secret = self.execute

    def tick(self):
        while not self.done.is_set():
            self.log["heartbeats"].append(self.dll.q23_now())
            self.done.wait(.01)
        self.log["heartbeats"].append(self.dll.q23_now())

    def execute(self, store, name, config, prompt, hooks, secret):
        assert "config" not in self.log
        cfg = self.log["config"] = json.loads(config)
        assert cfg["base_url"].startswith("http://127.0.0.1:") and cfg["desktop_tools"] == "readOnly"
        assert cfg["timeout_ms"] == 5000 and ("task_timeout_ms" in cfg) == self.explicit
        if self.explicit:
            assert cfg["task_timeout_ms"] == 1500
        self.beat = threading.Thread(target=self.tick)
        self.beat.start()
        if self.fault == "pressure":
            self.writer.stdin.write("start\n")
            self.writer.stdin.flush()
        self.dll.q23_begin()
        try:
            self.python_start = time.monotonic()
            self.log["entryNs"] = clock_ns()
            self.log["cpuNs"] = time.process_time_ns()
            raw = self.dll.q23_run(self.real, store, name, config, prompt, hooks, secret)
            self.log["pythonReturnUs"] = self.dll.q23_now()
            self.log["cpuNs"] = time.process_time_ns() - self.log["cpuNs"]
            self.log["originUs"] = self.dll.q23_origin()
            assert raw
            self.log["result"] = json.loads(C.string_at(raw))
            if self.fault == "measure":
                # 单独扩大 Python 观察窗口，C 返回值和真实任务时钟均未修改。
                time.sleep(2)
            self.log["wrapperReturnUs"] = self.dll.q23_now()
            return raw
        finally:
            self.done.set()

    def inject(self, handler, index):
        if index != self.target or self.fault not in ("wire", "gil", "lock"):
            return
        mark = dict(index=index, beginUs=self.dll.q23_now())
        self.log["injected"].append(mark)
        if self.fault == "lock":
            self.writer.stdin.write("hold\n")
            self.writer.stdin.flush()
            acquired = self.writer.stdout.readline().split()
            assert acquired[0] == "acquired"
            mark["acquiredNs"] = int(acquired[1])
        elif self.fault == "wire":
            time.sleep(2)
        else:
            self.starver = threading.Timer(.04, self.holder)
            self.starver.start()
            assert self.dll.q23_wait_for_signal() == 1
        mark["endUs"] = self.dll.q23_now()
        if self.fault in ("wire", "gil"):
            connection = handler.connection
            if select.select([connection], [], [], 0)[0] and not connection.recv(1, socket.MSG_PEEK):
                mark["eof"] = True
                raise Closed

    def observe(self):
        trial = self
        module, name = (ctx, "TimeoutPeer") if self.context else (aux, "ChatPeer")
        parent = getattr(module, name)
        # 首个请求前也可能截止。在服务器就绪时保存引用，避免遗漏零请求的 SQL 和重开结果。
        server_module, server_name = ((ctx, "ThreadServer") if self.context or not self.explicit else
                                      (aux.http.server, "ThreadingHTTPServer"))

        class ObservedServer(getattr(server_module, server_name)):
            def server_activate(self):
                super().server_activate()
                trial.peer = self

        setattr(server_module, server_name, ObservedServer)

        class Timed(parent):
            def do_POST(self):
                assert trial.peer is self.server
                complete = threading.Event()
                trial.handlers.append(complete)
                self.sample = dict(handlerUs=trial.dll.q23_now())
                trial.log["handlers"].append(self.sample)
                try:
                    super().do_POST()
                except (Closed, BrokenPipeError, ConnectionResetError) as exc:
                    self.sample["closed"] = type(exc).__name__
                except Exception:
                    trial.log["errors"].append(traceback.format_exc())
                finally:
                    self.sample["endUs"] = trial.dll.q23_now()
                    complete.set()

            def response(self, request, size):
                self.number = len(self.server.requests)
                self.sample.update(index=self.number, parsedUs=trial.dll.q23_now())
                trial.dll.q22_mark(self.number)
                return super().response(request, size)

            def send_response(self, status, *args):
                self.sample["readyUs"] = trial.dll.q23_now()
                trial.inject(self, self.number)
                self.sample["headersUs"] = trial.dll.q23_now()
                return super().send_response(status, *args)

        setattr(module, name, Timed)
        return Timed

    def unlimited(self, peer_class):
        # 缺省总限单独运行。不得把原 task 用例的预算改成零或改写其预期。
        self.state.mkdir(parents=True, mode=0o700)
        self.work.mkdir(mode=0o700)
        for path, text in ctx.FILES.items():
            source = self.work / path
            source.write_text(text)
            source.chmod(0o444)
        with ctx.ThreadServer(("127.0.0.1", 0), peer_class) as peer:
            peer.mode, peer.case = "recover", self.case
            peer.full_receipts, peer.requests, peer.errors, peer.arrivals = [], [], [], []
            peer.summarized_facts, peer.covered = set(), {}
            peer.stalled, peer.sent_prefix, peer.release = threading.Event(), threading.Event(), threading.Event()
            thread = threading.Thread(target=peer.serve_forever, args=(.02,))
            thread.start()
            try:
                db = self.sdk.lib.dc_open(os.fsencode(self.state))
                assert db
                try:
                    title = b"Owned stream timeout" if self.context else b"Chat auxiliary summary"
                    assert self.sdk.lib.dc_add_chat(db, b"owned", title, os.fsencode(self.work))
                    config = ctx.wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-context",
                                           protocol="chat", stream=True, desktop_tools="readOnly", max_tokens=128,
                                           system_prompt=ctx.SYSTEM, enable_thinking=False, timeout_ms=5000))
                    peer.started = time.monotonic()
                    self.sdk.take(self.execute(db, b"owned", config, ctx.PROMPT.encode(), None, ctx.SECRET))
                finally:
                    peer.release.set()
                    self.sdk.lib.dc_close(db)
            finally:
                peer.shutdown()
                thread.join()

    def capture(self):
        if self.writer:
            self.writer.stdin.close()
            record = self.writer.stdout.read()
            self.writer.stdout.close()
            assert self.writer.wait(timeout=5) == 0
            if self.fault == "pressure":
                self.log["commitsNs"] = json.loads(record)
            elif record:
                last = record.split()
                assert last[0] == "released"
                self.log["releasedNs"] = int(last[1])
        if self.starver:
            self.starver.join()
        if hasattr(self, "beat"):
            self.beat.join()
        for event in self.handlers:
            assert event.wait(5)
        self.dll.q23_finish(os.fsencode(self.dest / "timeline.csv"))
        assert self.peer is not None
        peer = self.peer
        self.log["errors"].extend(peer.errors)
        self.log["requests"] = [dict(phase=r["phase"], bytes=r["bytes"], stream=r["stream"],
                                     wireUs={k: round((v - self.python_start) * 1e6) for k, v in r["timing"].items()},
                                     sent=("sent" in r["timing"]), prefix=("prefix" in r["timing"]))
                                for r in peer.requests]
        self.log["replyCount"] = len(peer.full_receipts)
        self.log["covered"] = peer.covered
        self.log["httpBefore"] = len(peer.requests)
        with receipt_reader(self.state) as db:
            raw, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
            # 只查看本夹具的既有超时进度记录，禁止把其他事件正文写入报告。
            self.log["progress"] = [dict(run=run, body=json.loads(body)) for run, body in db.execute(
                "SELECT run,body FROM conversation_events WHERE chat='owned' AND type='turn.timeout.progress' ORDER BY id")]
        self.log["savedSHA256"] = sha(raw.encode())
        self.log["snapshots"] = []
        for _ in range(2):
            db = self.sdk.lib.dc_open(os.fsencode(self.state))
            assert db
            try:
                messages = self.sdk.take(self.sdk.lib.dc_messages(db, b"owned"))
            finally:
                self.sdk.lib.dc_close(db)
            data, original = snapshot(self.sdk, self.state, messages, peer, self.work)
            self.log["snapshots"].append(data)
        self.log["trace"] = [dict(ms=e["ms"], kind=e["kind"], attempt=e["attempt"],
                                  body=e["body"] if e["kind"].endswith((".metrics", ".end")) else None)
                             for e in original[2]]
        self.log["filesUnchanged"] = {p.name: p.read_text() for p in self.work.iterdir()} == ctx.FILES
        self.log["partial"] = any(marker in json.dumps(original) for marker in
                                  (ctx.PARTIAL, aux.AUX_PARTIAL, ctx.SECRET.decode()))
        ctx.assert_paired(original[0]["messages"])
        from desktop_provider_context_recovery import check_source_receipt
        for index, row in enumerate(original[1], 1):
            if row[4] == "committed":
                path = list(ctx.FILES)[index - 1]
                check_source_receipt("recover", index, path, ctx.FILES[path], row[6])
        if not self.explicit:
            ctx.receipt_state(self.state, peer.full_receipts, "recover")
            ctx.verify_trace(self.sdk, self.state, peer.requests, self.log["result"]["status"], no_retry=True)

    def run(self):
        peer = self.observe()
        if self.fault in ("lock", "pressure"):
            args = ["--lock", str(self.state / "conversations.sqlite")] if self.fault == "lock" else ["--pressure"]
            self.writer = subprocess.Popen([sys.executable, "-B", str(Path(__file__).resolve()), *args],
                                           stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            assert self.writer.stdout.readline().strip() == "ready"
        try:
            try:
                if not self.explicit:
                    self.unlimited(peer)
                elif self.context:
                    ctx.run(self.sdk, Path.cwd(), self.case, False)
                else:
                    aux.run(self.sdk, Path.cwd(), self.case)
            except AssertionError as exc:
                frame = traceback.extract_tb(exc.__traceback__)[-1]
                self.log["assertion"] = dict(file=Path(frame.filename).name, line=frame.lineno, source=frame.line)
                raise
            finally:
                self.capture()
                self.log["captured"] = True
        finally:
            save(self.dest / "observation.json", self.log)


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__ and Path.cwd().is_relative_to(OUT / ".work")
    if sys.argv[1] == "--lock":
        locker(sys.argv[2])
    elif sys.argv[1] == "--pressure":
        pressure()
    else:
        dest, probe, key, fixture, fault, policy = sys.argv[1:]
        Trial(Path(dest), probe, LIBS[key], fixture, fault, policy).run()
