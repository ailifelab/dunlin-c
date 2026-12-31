"""Real provider-routed retry, saved tool effects and hard-kill recovery."""
import collections
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite as sqlite


sdk_path = str(Path(sys.argv[1]).resolve())
sdk = C.CDLL(sdk_path)
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_workspace_request", [P, S], P),
    ("dc_run_with_secret", [P, S, S, S, P, S], P),
]:
    f = getattr(sdk, name)
    f.argtypes, f.restype = args, result

Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancel", Cancel)]


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def encoded(value):
    return json.dumps(value).encode()


def run(store, chat, config, text, hooks):
    prompt = text.encode() if text is not None else None
    return take(sdk.dc_run_with_secret(store, chat.encode(), encoded(config), prompt,
                                      C.byref(hooks) if hooks is not None else None, b""))


arguments = dict(path="effect.txt", text="one approved effect", expected_sha256="new")


def authorize(_, name, raw):
    return int(name == b"write_file" and json.loads(raw) == arguments)


if len(sys.argv) > 2 and sys.argv[2] == "--child":
    directory, phase, configuration = sys.argv[3:]
    config = json.loads(configuration)
    store = sdk.dc_open(os.fsencode(directory))
    assert store

    @Event
    def park(_, name, body):
        ordinal = {"scheduled": 1, "always-scheduled": 65}.get(phase)
        if name == b"model.retry.scheduled" and ordinal == json.loads(body)["attempt"]:
            print("scheduled", flush=True)
            time.sleep(60)

    hooks = Hooks(None, park, Approve(authorize), Cancel(lambda _: 0))
    try:
        print(run(store, phase, config, phase, hooks), flush=True)
    finally:
        sdk.dc_close(store)
    raise SystemExit("expected parent to kill the retry process")


calls = collections.Counter()
errors = []
started = threading.Event()
release_started = threading.Event()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = body["messages"]
            case = next(m["content"] for m in reversed(messages) if m["role"] == "user")
            calls[case] += 1
            count = calls[case]
            if case == "pre-frame-disconnect" and count == 1:
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", "200")
                self.end_headers()
                return
            reply, code, delay, partial = "done", 200, None, False
            tool, response_error = None, None
            if case == "rate" and count == 1:
                code, delay = 429, "1"
            elif case in ("interim-retry-after", "interim-and-final-retry-after") and count == 1:
                self.wfile.write(b"HTTP/1.1 103 Early Hints\r\nRetry-After: 60\r\n\r\n")
                code = 503
                if case == "interim-and-final-retry-after":
                    delay = "0.025"
            elif case in ("fractional-rate", "fractional-cancel") and count == 1:
                code, delay = 429, "0.25"
            elif case == "fractional-cap" and count == 1:
                code, delay = 503, "0.046"
            elif case in ("integer-overflow-rate", "integer-overflow-server") and count == 1:
                code = 429 if case == "integer-overflow-rate" else 503
                delay = "18446744073709551616"
            elif case in ("custom-server", "custom-cap", "custom-zero"):
                code = 503
                delay = "1" if case == "custom-cap" else None
            elif case == "custom-rate":
                code = 429
            elif case in ("always-auth", "always-permanent") and count == 1:
                code = 403 if case == "always-auth" else 400
            elif case == "always-cap" and count == 1:
                code, delay = 503, "5"
            elif case in ("always-cancel", "always-budget"):
                code = 503
            elif case == "always-repair" and count == 1:
                response_error = "invalid_tool_call"
            elif case == "always-protocol" and count == 1:
                response_error = "invalid_response"
            elif case in ("exhaust", "cancel", "limit", "disabled"):
                code, delay = 503, "1"
            elif case == "long":
                code, delay = 503, "11"
            elif case == "auth":
                code = 403
            elif case in ("empty", "empty-stream") and count == 1:
                reply = ""
            elif case in ("visible", "always-visible") and count == 1:
                partial, reply = True, "visible incomplete reply"
            elif case == "partial-tool" and count == 1:
                partial = True
                tool = dict(type="function", id="unfinished-write", function=dict(
                    name="write_file", arguments='{"path":"effect.txt",'))
            elif case in ("scheduled", "started", "paired", "always-scheduled"):
                if count == 1:
                    tool = dict(type="function", id="owned-write", function=dict(
                        name="write_file", arguments=json.dumps(arguments)))
                else:
                    assert messages[-1]["role"] == "tool", messages
                    assert messages[-1]["tool_call_id"] == "owned-write"
                    assert len([m for m in messages if m["role"] == "tool"]) == 1
                    if case == "always-scheduled" and count <= 66:
                        code = 503
                    elif count == 2:
                        code, delay = 503, "1"
                    elif case == "started":
                        started.set()
                        release_started.wait(10)
            message = dict(role="assistant", content=None if tool else reply)
            if tool:
                message["tool_calls"] = [tool]
            finish = "tool_calls" if tool else "stop"
            if body.get("stream") and code == 200:
                if tool:
                    tool["index"] = 0
                packet = dict(choices=[dict(index=0, delta=message, finish_reason=None)])
                end = dict(choices=[dict(index=0, delta={}, finish_reason=finish)])
                wire = b"data: " + encoded(packet) + b"\n\n"
                if not partial:
                    wire += b"data: " + encoded(end) + b"\n\ndata: [DONE]\n\n"
                media = "text/event-stream"
            else:
                wire = encoded(dict(error=dict(code=response_error))) if response_error else encoded(
                    dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
                media = "application/json"
            self.send_response(code)
            if delay:
                self.send_header("Retry-After", delay)
            self.send_header("Content-Type", media)
            self.send_header("Content-Length", str(len(wire) + (2048 if partial else 0)))
            self.end_headers()
            self.wfile.write(wire)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as error:
            errors.append(repr(error))


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with tempfile.TemporaryDirectory(prefix="dunlin-step-retry-") as folder, \
        Server(("127.0.0.1", 0), Peer) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = Path(folder)
    data = root / "state"
    data.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(data))
    assert store
    events, approvals = [], []
    cancel_at = []

    @Event
    def record(_, name, payload):
        events.append((name, payload))
        if name == b"model.retry.scheduled" and len(cancel_at) == 1:
            cancel_at.append(time.monotonic() + .12)

    @Approve
    def approve(context, name, raw):
        approvals.append((name, json.loads(raw)))
        return authorize(context, name, raw)

    @Cancel
    def cancelled(_):
        return int(len(cancel_at) == 2 and time.monotonic() >= cancel_at[1])

    hooks = Hooks(None, record, approve, cancelled)

    def req(op, **kwargs):
        return take(sdk.dc_workspace_request(store, encoded(dict(op=op, **kwargs))))

    def add(case):
        work = root / case
        work.mkdir()
        assert sdk.dc_add_chat(store, case.encode(), case.encode(), os.fsencode(work))
        return work

    def checkpoint(chat):
        with sqlite.connect(data / "conversations.sqlite") as db:
            return json.loads(db.execute("SELECT state FROM chats WHERE id=?", (chat,)).fetchone()[0] or "{}")

    try:
        endpoint = "http://127.0.0.1:{}/v1".format(server.server_port)
        common = dict(endpoint=endpoint, protocolName="chat", authentication="none")
        custom = dict(mode="normal", maxRetries=2, retryableCodes=["SERVER"],
                      backoff=dict(initialDelayMs=30, maxDelayMs=45, jitterRatio=0))
        always = dict(mode="always", backoff=dict(initialDelayMs=20, maxDelayMs=40, jitterRatio=0))
        providers = [dict(common, id="retry", name="Retry", retryPolicy="normal"),
                     dict(common, id="plain", name="Plain"),
                     dict(common, id="custom", name="Custom", retryPolicy=custom),
                     dict(common, id="always", name="Always", retryPolicy=always)]
        models = [dict(common, id=p["id"], providerID=p["id"], name=p["name"], model="fixture", maxOutput=128)
                  for p in providers]
        for candidate in (
            "always", dict(mode="invalid"), dict(custom, maxRetries=65),
            dict(custom, maxRetries=True), dict(custom, retryableCodes=["AUTH"]),
            dict(custom, retryableCodes=["SERVER", "SERVER"]),
            dict(custom, backoff=dict(initialDelayMs=50, maxDelayMs=40)),
            dict(custom, backoff=dict(jitterRatio=1.1)), dict(custom, extra=True),
        ):
            invalid = req("config.save", revision=0, providers=providers[:2]+[
                dict(providers[2], retryPolicy=candidate), providers[3]], models=models)
            assert not invalid["ok"], (candidate, invalid)
        registry = req("config.save", revision=0, providers=providers, models=models)
        assert registry["ok"], registry
        revision = registry["data"]["revision"]
        configs = {name: req("config.model", id=name, revision=revision)["data"]
                   for name in ("retry", "plain", "custom", "always")}
        assert configs["retry"]["desktop_retry_policy"] == "normal"
        assert "desktop_retry_policy" not in configs["plain"]
        assert configs["custom"]["desktop_retry_policy"] == custom
        assert configs["always"]["desktop_retry_policy"] == always
        config = dict(configs["retry"], stream=False, desktop_tools="ask")

        comparisons = []

        def group(case, status, attempts, **override):
            add(case)
            events.clear()
            result = run(store, case, dict(config, **override), case, hooks)
            assert result["status"] == status and calls[case] == attempts, (case, result, calls, errors)
            scheduled = [json.loads(body) for name, body in events if name == b"model.retry.scheduled"]
            if case in ("rate", "exhaust", "long", "auth", "cancel", "empty"):
                waits = [row["delay_ms"] for row in scheduled]
                if case == "empty":
                    assert len(waits) == 1 and 450 <= waits[0] <= 550
                    waits = ["initial-window"]
                comparisons.append(dict(id=case, accepted=result["status"] == "completed",
                    attempts=calls[case], scheduled=[row["attempt"] for row in scheduled],
                    started=[json.loads(body)["attempt"] for name, body in events if name == b"model.retry.started"],
                    waits=waits))
            return scheduled

        assert not group("integer-overflow-rate", "failed", 1)
        assert not group("integer-overflow-server", "failed", 1, desktop_retry_policy=custom)
        print("PASS oversized integer Retry-After prevents bounded retries", flush=True)

        assert group("pre-frame-disconnect", "completed", 2, stream=True)
        assert not any(name == b"delta" and body != b"done" for name, body in events)
        print("PASS first-frame transport disconnect retries and completes", flush=True)

        rate = group("rate", "completed", 2)
        assert [row["delay_ms"] for row in rate] == [1000]
        for case, expected in (("interim-retry-after", 30), ("interim-and-final-retry-after", 25)):
            scheduled = group(case, "completed", 2, desktop_retry_policy=custom)
            assert [row["delay_ms"] for row in scheduled] == [expected], (case, scheduled)
            assert [json.loads(body)["attempt"] for name, body in events if name == b"model.retry.started"] == [1]
        print("PASS interim Retry-After cannot change Desktop scheduling; final field still applies", flush=True)
        assert [row["delay_ms"] for row in group("fractional-rate", "completed", 2)] == [250]
        assert [json.loads(body)["attempt"] for name, body in events if name == b"model.retry.started"] == [1]
        assert not group("fractional-cap", "failed", 1, desktop_retry_policy=custom)
        cancel_at.append(0)
        assert [row["delay_ms"] for row in group("fractional-cancel", "cancelled", 1)] == [250]
        assert not any(name == b"model.retry.started" for name, _ in events)
        cancel_at.clear()
        print("PASS fractional retry delay reaches the model schedule, bounded cap and cancellation", flush=True)
        exhausted = group("exhaust", "failed", 6)
        assert [row["attempt"] for row in exhausted] == [1, 2, 3, 4, 5]
        assert not group("long", "failed", 1)
        assert not group("auth", "failed", 1)
        assert not group("limit", "failed", 1, task_timeout_ms=800)
        assert not group("visible", "failed", 1, stream=True)
        assert group("empty", "completed", 2)
        assert group("empty-stream", "completed", 2, stream=True)
        assert group("partial-tool", "completed", 2, stream=True)
        assert not approvals and not (root / "partial-tool" / "effect.txt").exists()
        custom_config = dict(configs["custom"], stream=False, desktop_tools="ask")
        custom_observations = []
        for case, requests, waits in (
            ("custom-server", 3, [30, 45]), ("custom-rate", 1, []),
            ("custom-cap", 1, []), ("custom-zero", 1, []),
        ):
            add(case)
            events.clear()
            selected = custom_config if case != "custom-zero" else dict(
                custom_config, desktop_retry_policy=dict(custom, maxRetries=0))
            result = run(store, case, selected, case, hooks)
            scheduled = [json.loads(body) for name, body in events if name == b"model.retry.scheduled"]
            began = [json.loads(body)["attempt"] for name, body in events if name == b"model.retry.started"]
            assert result["status"] == "failed" and calls[case] == requests, (case, result, calls)
            assert [row["delay_ms"] for row in scheduled] == waits, (case, scheduled)
            custom_observations.append(dict(id=case, accepted=False, attempts=calls[case],
                scheduled=[row["attempt"] for row in scheduled], started=began, waits=waits))
        add("disabled")
        assert run(store, "disabled", dict(configs["plain"], stream=False), "disabled", hooks)["status"] == "failed"
        assert calls["disabled"] == 1
        cancel_at.append(0)
        assert len(group("cancel", "cancelled", 1)) == 1
        assert not any(name == b"model.retry.started" for name, _ in events)
        cancel_at.clear()
        # macOS 默认项目工具面不暴露原版 write_file，只有用到该入口的夹具显式选择对应协议。
        file_surface = dict(desktop_file_profile="dsh-rc3") if sys.platform == "darwin" else {}
        assert len(group("paired", "completed", 3, **file_surface)) == 1
        assert approvals == [(b"write_file", arguments)]
        assert (root / "paired" / "effect.txt").read_text() == arguments["text"]
        print("PASS provider policy, bounded attempts, Retry-After, auth, total budget, empty reply, cancellation and one real file effect", flush=True)

        always_config = dict(configs["always"], stream=False, desktop_tools="ask")
        always_observations = []
        for case, status, requests, waits in (
            ("always-auth", "completed", 2, [20]),
            ("always-permanent", "completed", 2, [20]),
            ("always-cap", "completed", 2, [20]),
            ("always-protocol", "completed", 2, [20]),
            ("always-repair", "completed", 2, []),
            ("always-visible", "failed", 1, []),
            ("always-cancel", "cancelled", 1, [300]),
            ("always-budget", "timeout", 1, []),
        ):
            add(case)
            events.clear()
            selected = dict(always_config)
            if case == "always-visible":
                selected["stream"] = True
            if case in ("always-cancel", "always-budget"):
                selected["desktop_retry_policy"] = dict(
                    always, backoff=dict(initialDelayMs=300, maxDelayMs=300, jitterRatio=0))
            if case == "always-cancel":
                cancel_at.append(0)
            if case == "always-budget":
                selected["task_timeout_ms"] = 250
            result = run(store, case, selected, case, hooks)
            cancel_at.clear()
            scheduled = [json.loads(body) for name, body in events if name == b"model.retry.scheduled"]
            began = [json.loads(body)["attempt"] for name, body in events if name == b"model.retry.started"]
            assert result["status"] == status and calls[case] == requests, (case, result, calls)
            assert [row["delay_ms"] for row in scheduled] == waits, (case, scheduled)
            if case == "always-repair":
                assert any(name == b"model.proposal_retry" for name, _ in events)
            if case in ("always-auth", "always-permanent", "always-cap", "always-protocol", "always-cancel"):
                always_observations.append(dict(id=case, accepted=status == "completed",
                    attempts=calls[case], scheduled=[row["attempt"] for row in scheduled],
                    started=began, waits=waits))
        assert approvals == [(b"write_file", arguments)]
        print("PASS always provider failures, capped fallback, deadline, cancellation, visible output and repair precedence", flush=True)

        for phase in ("scheduled", "started", "always-scheduled"):
            ordinal = 65 if phase == "always-scheduled" else 1
            expected_phase = "started" if phase == "started" else "scheduled"
            work = add(phase)
            release_started.clear()
            sdk.dc_close(store)
            store = None
            original_config = custom_config if phase == "scheduled" else config
            if phase == "scheduled":
                original_config = dict(custom_config, desktop_retry_policy=dict(
                    custom, backoff=dict(initialDelayMs=30, maxDelayMs=1000, jitterRatio=0)))
            elif phase == "always-scheduled":
                original_config = dict(always_config, desktop_retry_policy=dict(
                    always, backoff=dict(initialDelayMs=1, maxDelayMs=1, jitterRatio=0)))
            original_config = dict(original_config, **file_surface)
            proc = subprocess.Popen([sys.executable, "-B", __file__, sdk_path, "--child",
                                     str(data), phase, json.dumps(original_config)], stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + (20 if ordinal > 1 else 7)
                while time.monotonic() < deadline:
                    if proc.poll() is not None:
                        raise AssertionError(("child exited before kill", phase, calls, proc.returncode))
                    state = checkpoint(phase)
                    retry = state.get("model_retry", {})
                    if retry.get("phase") == expected_phase and retry.get("attempt") == ordinal and (
                            expected_phase == "scheduled" or started.is_set()):
                        break
                    time.sleep(.03)
                else:
                    raise AssertionError(("retry checkpoint never reached", phase, state, calls, errors))
                assert state["version"] == 3 and state["active"]
                assert state["rounds"] == 2
                assert (work / "effect.txt").read_text() == arguments["text"]
                original = (work / "effect.txt").stat().st_mtime_ns
                before = calls[phase]
            finally:
                if proc.poll() is None:
                    proc.kill()
                proc.communicate(timeout=5)
                release_started.set()
            store = sdk.dc_open(os.fsencode(data))
            assert store
            resume_config = (dict(original_config, desktop_retry_policy=dict(custom, maxRetries=0))
                             if expected_phase == "scheduled" else dict(config, **file_surface))
            result = run(store, phase, resume_config, None, hooks)
            assert result["status"] == ("completed" if expected_phase == "scheduled" else "failed"), (phase, result)
            assert calls[phase] == before + (expected_phase == "scheduled")
            assert original == (work / "effect.txt").stat().st_mtime_ns
            assert checkpoint(phase)["version"] in (1, 2) and not checkpoint(phase)["active"]
        assert not errors, errors
        print("PASS hard kill after scheduling, including retry 65, resumes the same step without replay; after upload refuses replay")
        if len(sys.argv) > 2 and sys.argv[2] == "--comparison":
            for observation in comparisons:
                print(json.dumps(observation, separators=(",", ":")))
        if len(sys.argv) > 2 and sys.argv[2] == "--custom-comparison":
            for observation in custom_observations:
                print(json.dumps(observation, separators=(",", ":")))
        if len(sys.argv) > 2 and sys.argv[2] == "--always-comparison":
            for observation in always_observations:
                print(json.dumps(observation, separators=(",", ":")))
    finally:
        if store:
            sdk.dc_close(store)
        release_started.set()
        server.shutdown()
