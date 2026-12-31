"""Real isolated UI. Arguments: case new-stage acceptance.app opener AX-driver dylib new-log.

The opener takes app/data/home/tmp. The driver checks PID and bundle path before
each dump, action or quit. Only synthetic traffic on loopback is accepted.
"""
import ctypes as C
import http.server
import json
import os
import plistlib
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path

from desktop_skill_draft_management import wire
from macos_trajectory_usage import ANSWER, PROMPT, Model, SDK, seed, wait

PRIVATE = "PRIVATE-UNCOMMITTED-FRAGMENT"
ROUTE = "/v1/chat/completions"


class Interrupt(Model):
    def do_POST(self):
        server = self.server
        server.calls += 1
        assert not self.headers.get("Authorization")
        if server.calls > 1:
            assert server.calls == 2 and server.allow.is_set()
            return super().do_POST()
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.path == ROUTE and request["model"] == "trajectory-fixture"
        assert request["stream"] and any(m.get("content") == PROMPT for m in request["messages"])
        if server.case == "stop":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            delta = dict(role="assistant", content=PRIVATE)
            self.wfile.write(b"data: " + wire(dict(choices=[dict(index=0, delta=delta, finish_reason=None)])) + b"\n\n")
            self.wfile.flush()
            server.release.wait(40)
            return
        code = "insufficient_quota" if server.case == "manual" else "rate_limit_exceeded"
        body = wire(dict(error=dict(code=code, message=PRIVATE)))
        server.sent = time.time()
        self.send_response(429)
        if server.case == "delay":
            self.send_header("Retry-After", "3600")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    case = sys.argv[1]
    assert case in ("manual", "auto", "delay", "stop")
    stage, app, opener, driver, lib, log = map(lambda arg: Path(arg).resolve(), sys.argv[2:])
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    assert info["CFBundleIdentifier"] == "org.dunlin.desktop.acceptance"
    home, tmp, data = (stage / name for name in ("home", "tmp", "data"))
    for path in (stage, home, tmp, data, log):
        path.mkdir(mode=0o700)
    sdk = SDK(lib)
    sdk.lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
    sdk.lib.dc_read_view.restype = C.c_void_p

    def read(op, **kw):
        raw = wire(dict(op=op, chat="owned-trajectory", **kw))
        result = sdk.take(sdk.lib.dc_read_view(os.fsencode(data), raw))
        assert result["ok"], result
        return result["data"]

    def save(name, obj):
        (log / name).write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n")

    def snapshot(name):
        outcome, = read("chat.outcomes")
        segment, = read("trace.segments")["items"]
        messages = read("chat.messages")
        assert outcome["retryRun"] == segment["run"] and outcome["id"].startswith(segment["run"] + ":")
        assert outcome["status"] == (2 if case == "stop" else 1)
        assert outcome["detail"] == {"manual": "model HTTP 429 (quota exhausted)",
                                     "delay": "model HTTP 429 (rate limited)", "stop": "cancelled"}[case]

        def events(after):
            return read("trace.events", segment=segment["id"], after=after)

        page = events(0)
        rows = page["items"]
        ids = [row["id"] for row in rows]
        assert ids and ids == sorted(set(ids)) and page["nextCursor"] == ids[-1]
        assert not page["more"] and all("body" not in row for row in rows)
        assert events(ids[0])["items"] == rows[1:] and not events(ids[-1])["items"]
        assert PROMPT not in str(page)
        result = dict(outcome=outcome, messages=messages, segment=segment, page=page)
        assert PRIVATE not in str(result)
        if case == "delay":
            records = json.loads((data / "quota-limits.json").read_text())["records"]
            ticket, = records.values() if isinstance(records, dict) else records
            assert ticket["automatic"] is False and ticket["attempts"] == 0
            deadline = ticket["retryAfter"] + 978307200  # Foundation reference date
            assert int(deadline - server.sent) == 3600
            result["deadline"] = deadline
        save(name + ".json", result)
        return result

    @contextmanager
    def launch(name):
        pid = subprocess.check_output([opener, app, data, home, tmp], text=True, timeout=20).strip()

        def act(*args):
            return subprocess.check_output([driver, pid, app, *args], text=True, timeout=10)

        def view(needle):
            def find():
                output = act("dump")
                (log / (name + ".ax")).write_text(output)
                return output if needle in output else None
            return wait(find, needle)

        try:
            view("chat.row.owned-trajectory")
            act("chat.row.owned-trajectory")
            view("chat.send")
            yield act, view
        finally:
            server.release.set()
            act("quit")

            def exited():
                try:
                    os.kill(int(pid), 0)
                except ProcessLookupError:
                    return True
            wait(exited, "isolated app exit")

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Interrupt) as server:
        server.case = case
        server.calls = server.accepted = 0
        server.allow, server.release, server.release_usage = (threading.Event() for _ in range(3))
        server.release_usage.set()
        if case == "auto":
            server.allow.set()
        seed(lib, data, f"http://127.0.0.1:{server.server_port}/v1")
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            launches = ("live", "reopen") if case == "auto" else ("live", "cold", "reopen")
            for name in launches:
                with launch(name) as (act, view):
                    if name == "live":
                        act("chat.input", PROMPT)
                        view(PROMPT)
                        act("chat.send")
                        if case == "stop":
                            (log / "partial.ax").write_text(view(PRIVATE))
                            act("chat.stop")
                    if name != "reopen" and case != "auto":
                        card = view("任务已暂停" if case == "stop" else "服务商限流，任务已暂停")
                        if case != "stop":
                            card = view("AXButton chat.outcome.retry  手动重试  true")
                            assert "服务商限流，任务已暂停" in card and "进度已保存" in card
                        assert PRIVATE not in card and server.calls == 1
                        current = snapshot(name)
                        if case == "delay":
                            assert "服务商建议重试时间" in card
                            assert time.strftime("%H:%M:%S", time.localtime(current["deadline"])) in card
                        if name == "live":
                            initial = current
                            continue
                        assert initial == current
                        if case != "manual":
                            break
                        server.allow.set()
                        act("chat.outcome.retry")
                    assert PRIVATE not in view(ANSWER)
                    rows = read("chat.messages")
                    assert [row["content"] for row in rows] == [PROMPT, ANSWER]
                    if name == "reopen":
                        assert rows == settled
                    else:
                        settled = rows
                        save("settled.json", rows)
        finally:
            server.shutdown()
            save("counts", [server.calls, server.accepted])
        expected = int(case in ("auto", "manual"))
        assert (server.calls, server.accepted) == (1 + expected, expected)
        print("PASS", case, "requests", server.calls, "replies", server.accepted)


if __name__ == "__main__":
    main()
