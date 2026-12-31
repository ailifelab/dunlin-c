"""真实回环连接比较正常拒绝、空正文与服务在状态行后断开，不接触系统凭据。"""
import ctypes as c
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Thread

sdk = c.CDLL(str(Path(sys.argv[1]).resolve(strict=True)))
ptr, string = c.c_void_p, c.c_char_p
for name, args, result in [
    ("dc_open", [string], ptr), ("dc_close", [ptr], None), ("dc_free", [ptr], None),
    ("dc_test_connection", [ptr, string, string, ptr], ptr)
]:
    call = getattr(sdk, name)
    call.argtypes, call.restype = args, result


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append(self.headers.get("Authorization") == "Bearer synthetic-only"
                                 and not request.get("tools"))
        code, mode = self.server.fixture
        if code == 200:
            body = b'{"choices":[{"message":{"role":"assistant","content":"OK"},"finish_reason":"stop"}]}'
        else:
            body = b'{"error":{"message":"private-reply"}}' if mode == "body" else b""
        self.send_response(code)
        self.send_header("Content-Length", str(len(body) + (10 if mode == "interrupted" else 0)))
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True


failures = 0
with TemporaryDirectory() as home, ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
    peer.calls = []
    worker = Thread(target=peer.serve_forever)
    worker.start()
    try:
        store = sdk.dc_open(home.encode())
        assert store
        provider = dict(id="fixture-provider", routeID="local", name="Probe", testModel="fixture",
                        endpoint=f"http://127.0.0.1:{peer.server_port}/v1", protocolName="chat",
                        credentialRevision=2, credentialID="fixture-ref", authentication="bearer")
        try:
            for code, mode in [(c, m) for c in (401, 403) for m in ("body", "empty", "interrupted")] + [(200, "body")]:
                peer.fixture = code, mode
                raw = sdk.dc_test_connection(store, json.dumps(provider).encode(), b"synthetic-only", None)
                assert raw
                try:
                    reply = json.loads(c.string_at(raw))
                finally:
                    sdk.dc_free(raw)
                assert reply["ok"] and "synthetic-only" not in str(reply) and "private-reply" not in str(reply)
                data = reply["data"]
                actual = data["status"], data.get("httpStatus"), data.get("error")
                expected = ("passed", 200, None) if code == 200 else (
                    ("failed", None, "test_transport_error") if mode == "interrupted" else
                    ("failed", code, "test_http_error"))
                print("PASS" if actual == expected else "FAIL", code, mode, actual)
                failures += actual != expected
        finally:
            sdk.dc_close(store)
    finally:
        peer.shutdown()
        worker.join()
    assert peer.calls == [True] * 7
raise SystemExit(int(failures > 0))
