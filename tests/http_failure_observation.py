"""Observe the real curl transport and desktop ledger against loopback peers."""
import ctypes as C
from email.utils import formatdate
import http.server
import json
import os
from pathlib import Path
import socket
from socketserver import ThreadingMixIn
import ssl
import subprocess
import sys
import tempfile
import threading
import time


os.environ["NO_PROXY"] = os.environ["no_proxy"] = "127.0.0.1"
sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
Body = C.CFUNCTYPE(C.c_int, P, P, C.c_size_t)
Cancel = C.CFUNCTYPE(C.c_int, P)
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancel)]


class Request(C.Structure):
    _fields_ = [("url", S), ("json", S), ("bearer", S), ("stream", C.c_int),
                ("timeout_ms", C.c_long), ("user", P), ("body", Body), ("cancelled", Cancel)]


class RequestV2(C.Structure):
    _fields_ = [("request", Request), ("accept", S), ("headers", P), ("header_count", C.c_size_t)]


class Base(C.Structure):
    _fields_ = [("attempts", C.c_uint), ("curl_code", C.c_int), ("first_curl_code", C.c_int),
                ("os_error", C.c_long), ("ssl_verify_result", C.c_long), ("http_status", C.c_long),
                ("request_bytes", C.c_long), ("uploaded_bytes", C.c_int64),
                ("response_bytes", C.c_int64), ("elapsed_ms", C.c_uint64)]


class Facts(C.Structure):
    _fields_ = [("base", Base), ("failure", C.c_int), ("retry_after_ms", C.c_uint64)]


class LegacyStorage(C.Structure):
    _fields_ = [("base", Base), ("canary", C.c_uint64)]


for name, args, result in [
    ("dunlin_curl_post_observed_v2", [C.POINTER(RequestV2), C.POINTER(C.c_long), C.POINTER(Facts)], C.c_int),
    ("dunlin_curl_post_observed", [C.POINTER(RequestV2), C.POINTER(C.c_long), C.POINTER(Base)], C.c_int),
    ("dunlin_http_failure_name", [C.c_int], S),
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run_with_secret", [P, S, S, S, P, S], P), ("dc_read_trajectory", [S, S], P),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


SENSITIVE = b"provider-body-must-not-be-recorded"
seen = []


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        upload = self.rfile.read(int(self.headers["Content-Length"]))
        assert upload
        seen.append(self.path)
        actions = {
            "/ok": (200, None),
            "/rate": (429, "2"),
            "/rate-fractional": (429, "0.25"),
            "/server-fractional": (503, "1.075"),
            "/sub-millisecond": (429, "0.0001"),
            "/saturated-retry": (503, "18446744073709552.000"),
            "/saturated-integer": (429, "18446744073709551616"),
            "/saturated-milliseconds": (503, "18446744073709552"),
            "/largest-exact-integer": (503, "18446744073709551"),
            "/rate-date": (429, formatdate(time.time() + 30, usegmt=True)),
            "/invalid-delay": (429, "quux"),
            "/early-delay": (429, None),
            "/early-then-final-delay": (503, "0.125"),
            "/duplicate-delay": (429, ("1", "51")),
            "/combined-delay": (503, "2, 52"),
            "/server": (503, "11"),
            "/auth": (401, "2"),
            "/forbidden": (403, None),
            "/permanent": (400, None),
            "/partial": (200, None),
        }
        if self.path == "/stall":
            time.sleep(.75)
            return
        if self.path == "/drop":
            return
        status, delay = actions.get(self.path, (503, "2"))
        payload = b"ok" if status == 200 else SENSITIVE
        if self.path == "/v1/chat/completions":
            history = json.loads(upload)["messages"]
            if any(m["role"] == "user" and m["content"] == "two provider posts" for m in history):
                if history[-1]["role"] == "tool":
                    assert "held-observation" in history[-1]["content"]
                else:
                    call = dict(id="owned-read", type="function", function=dict(
                        name="read_file", arguments=json.dumps(dict(path="sample.txt"))))
                    result = dict(choices=[dict(index=0, finish_reason="tool_calls", message=dict(
                        role="assistant", content=None, tool_calls=[call]))])
                    status, delay, payload = 200, None, json.dumps(result).encode()
        if self.path in ("/early-delay", "/early-then-final-delay"):
            self.wfile.write(b"HTTP/1.1 103 Early Hints\r\nRetry-After: 60\r\n\r\n")
        self.send_response(status)
        if delay is not None:
            for field in delay if isinstance(delay, tuple) else (delay,):
                self.send_header("Retry-After", field)
        self.send_header("Content-Length", str(len(payload) + (10 if self.path == "/partial" else 0)))
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass


class Server(ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def exchange(url, timeout=1200, cancelled=False, legacy=False):
    chunks = []

    @Body
    def body(_, raw, size):
        chunks.append(C.string_at(raw, size))
        return 1

    @Cancel
    def cancel(_):
        return int(cancelled)

    request = RequestV2(Request(url.encode(), b"{}", None, 0, timeout, None, body, cancel),
                        b"application/json", None, 0)
    status = C.c_long(-1)
    if legacy:
        expected = 0x325634ABCDEFFEDC
        data = LegacyStorage(Base(), expected)
        rc = sdk.dunlin_curl_post_observed(C.byref(request), C.byref(status), C.byref(data.base))
        assert data.canary == expected
    else:
        data = Facts()
        rc = sdk.dunlin_curl_post_observed_v2(C.byref(request), C.byref(status), C.byref(data))
        assert data.base.http_status == status.value
    return rc, data, b"".join(chunks)


def kind(data):
    return sdk.dunlin_http_failure_name(data.failure).decode()


def value(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


with Server(("127.0.0.1", 0), Peer) as model:
    worker = threading.Thread(target=model.serve_forever, daemon=True)
    worker.start()
    root = "http://127.0.0.1:{}".format(model.server_port)
    try:
        rc, data, body = exchange(root + "/ok")
        assert rc == 0 and kind(data) == "none" and body == b"ok" and data.base.attempts == 1
        observed_delays = {}
        expected_delays = {
            "/early-delay": (429, 0),
            "/early-then-final-delay": (503, 125),
            "/duplicate-delay": (429, 0),
            "/combined-delay": (503, 0),
        }
        for path in expected_delays:
            _, data, body = exchange(root + path)
            assert not body and data.base.attempts == 1
            observed_delays[path] = (data.base.http_status, data.retry_after_ms)
        assert observed_delays == expected_delays, observed_delays
        print("PASS Retry-After applies only to a single final response field")
        for path, code, failure, delay in [
            ("/rate", 429, "rate_limit", 2000), ("/invalid-delay", 429, "rate_limit", 0),
            ("/rate-fractional", 429, "rate_limit", 250), ("/server-fractional", 503, "server", 1075),
            ("/sub-millisecond", 429, "rate_limit", 1),
            ("/saturated-retry", 503, "server", (1 << 64) - 1),
            ("/saturated-integer", 429, "rate_limit", (1 << 64) - 1),
            ("/saturated-milliseconds", 503, "server", (1 << 64) - 1),
            ("/largest-exact-integer", 503, "server", 18446744073709551000),
            ("/server", 503, "server", 11000), ("/auth", 401, "auth", 0),
            ("/forbidden", 403, "auth", 0), ("/permanent", 400, "permanent", 0),
        ]:
            before = len(seen)
            _, data, body = exchange(root + path)
            assert data.base.http_status == code and kind(data) == failure, (path, kind(data))
            assert data.retry_after_ms == delay and not body, (path, data.retry_after_ms)
            assert data.base.attempts == 1 and len(seen) == before + 1
        _, date, body = exchange(root + "/rate-date")
        assert kind(date) == "rate_limit" and 23000 <= date.retry_after_ms <= 30000 and not body
        rc, _, body = exchange(root + "/ok", legacy=True)
        assert rc == 0 and body == b"ok"
        print("PASS integer, fractional and date Retry-After, bounds, separate HTTP/auth classes, no failure body and legacy ABI")

        for path, wanted_body in [("/drop", b""), ("/partial", b"ok")]:
            rc, data, body = exchange(root + path)
            assert rc != 0 and kind(data) == "transport" and body == wanted_body
            assert data.base.uploaded_bytes == 2 and data.base.attempts == 1
        rc, data, _ = exchange(root + "/stall", timeout=100)
        assert rc == 2 and kind(data) == "timeout" and data.base.uploaded_bytes == 2
        before = len(seen)
        rc, data, _ = exchange(root + "/ok", cancelled=True)
        assert rc == 3 and kind(data) == "cancelled" and data.base.attempts == 0 and len(seen) == before
        with socket.socket() as unused:
            unused.bind(("127.0.0.1", 0))
            rc, data, _ = exchange("http://127.0.0.1:{}/closed".format(unused.getsockname()[1]))
            # A bound, non-listening socket can report refusal (Linux) or
            # wait for the connect deadline (macOS). Classify the actual result.
            if rc == 2:
                assert kind(data) == "timeout" and data.base.attempts == 1
            else:
                assert rc == 1 and kind(data) == "transport" and data.base.attempts == 2
            assert data.base.request_bytes == 0 and data.base.uploaded_bytes == 0
        print("PASS transport distinguishes pre-request reconnect/deadline, uploaded and partial response, timeout and cancellation")

        with tempfile.TemporaryDirectory(prefix="dunlin-http-facts-") as temporary:
            directory = Path(temporary)
            pem, key = str(directory / "peer.pem"), str(directory / "peer.key")
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                            "-days", "1", "-subj", "/CN=localhost", "-out", pem, "-keyout", key],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            with Server(("127.0.0.1", 0), Peer) as tls:
                context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                context.load_cert_chain(pem, key)
                tls.socket = context.wrap_socket(tls.socket, server_side=True)
                threading.Thread(target=tls.serve_forever, daemon=True).start()
                try:
                    endpoint = "https://127.0.0.1:{}".format(tls.server_port)
                    rc, data, body = exchange(endpoint + "/self-signed")
                    assert rc != 0 and kind(data) == "certificate" and data.base.attempts == 1 and not body
                    tls_state, tls_work = directory / "tls-state", directory / "tls-work"
                    tls_state.mkdir(mode=0o700)
                    tls_work.mkdir()
                    store = sdk.dc_open(os.fsencode(tls_state))
                    assert store
                    event_names = []
                    hook = Hooks(None, Event(lambda _, name, body: event_names.append(name)),
                                 Approve(), Cancel())
                    try:
                        assert sdk.dc_add_chat(store, b"tls", b"tls", os.fsencode(tls_work))
                        settings = dict(base_url=endpoint + "/v1", model="fixture", stream=False,
                                        desktop_retry_policy=dict(mode="always"), task_timeout_ms=4000)
                        result = value(sdk.dc_run_with_secret(store, b"tls", json.dumps(settings).encode(),
                                                             b"test TLS validation", C.byref(hook), b""))
                        assert result["status"] == "failed" and b"model.retry.scheduled" not in event_names, result
                    finally:
                        sdk.dc_close(store)
                finally:
                    tls.shutdown()
            print("PASS genuine untrusted TLS peer rejected by curl and Desktop always mode without retry")

            state, project = directory / "state", directory / "project"
            state.mkdir(mode=0o700)
            project.mkdir()
            store = sdk.dc_open(os.fsencode(state))
            assert store

            def trace(chat):
                namespace = os.fsencode(state)
                query = json.dumps(dict(op="trace.segments", chat=chat)).encode()
                segment = value(sdk.dc_read_trajectory(namespace, query))["data"]["items"][0]
                query = json.dumps(dict(op="trace.events", chat=chat, segment=segment["id"])).encode()
                events = value(sdk.dc_read_trajectory(namespace, query))["data"]["items"]
                return sorted(events, key=lambda event: event["id"])

            try:
                for protocol in ("chat", "responses"):
                    chat = protocol.encode()
                    assert sdk.dc_add_chat(store, chat, chat, os.fsencode(project))
                    config = dict(base_url=root + "/v1", model="fixture", protocol=protocol,
                                  stream=False, desktop_tools="noTools")
                    before = len(seen)
                    result = value(sdk.dc_run_with_secret(store, chat, json.dumps(config).encode(),
                                                         b"owned failure", None, b""))
                    assert result["status"] == "failed" and len(seen) == before + 1
                    events = trace(protocol)
                    facts = [row["body"] for row in events if row["kind"] == "model.transport"]
                    assert len(facts) == 1 and facts[0]["failure"] == "server", facts
                    assert facts[0]["retryAfterMs"] == 2000 and facts[0]["attempts"] == 1
                    assert SENSITIVE.decode() not in json.dumps(events)

                (project / "sample.txt").write_text("held-observation")
                chat = b"ordered"
                assert sdk.dc_add_chat(store, chat, chat, os.fsencode(project))
                config.update(protocol="chat", desktop_tools="ask")
                count = len(seen)
                result = value(sdk.dc_run_with_secret(store, chat, json.dumps(config).encode(),
                                                     b"two provider posts", None, b""))
                assert result["status"] == "failed" and len(seen) == count + 2
                events = trace("ordered")
                kinds = [event["kind"] for event in events]
                observed = [event["body"]["failure"] for event in events if event["kind"] == "model.transport"]
                assert observed == ["none", "server"], observed
                kept = {"model.request", "model.transport", "model.request.end", "tool.finalized"}
                assert [name for name in kinds if name in kept] == [
                    "model.request", "model.transport", "model.request.end", "tool.finalized",
                    "model.request", "model.transport", "model.request.end"], kinds
            finally:
                sdk.dc_close(store)
            print("PASS actual Chat and Responses ledger publishes typed facts in request order with retained tool observation")
    finally:
        model.shutdown()
        worker.join(3)
