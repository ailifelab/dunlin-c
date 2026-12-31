"""Python 3.6 回环夹具。只接收临时宿主的固定序列，不记录请求正文或凭据。"""

import json
import os
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler


CASES = (
    ("alpha", "expired", 64, 401, "invalid_api_key"),
    ("alpha", "alpha", 64, 429, "rate_limit_exceeded"),
    ("alpha", "alpha", 64, 200, "alpha-ready"),
    ("alpha", "alpha", 64, 429, "insufficient_quota"),
    ("beta", "beta", 96, 200, "beta-ready"),
    ("alpha", "alpha", 64, 200, "alpha-restored"),
)


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


class Handler(BaseHTTPRequestHandler):
    timeout = 4

    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        index = len(server.seen)
        check(index < len(CASES), "extra request")
        model, key, limit, status, value = CASES[index]
        check(self.path == "/" + model + "/v1/chat/completions", "endpoint")
        check(self.headers.get_all("Authorization") == ["Bearer synthetic-" + key], "credential")
        check(self.headers.get_content_type() == "application/json", "media type")
        size = int(self.headers["Content-Length"])
        check(0 < size <= 8192, "body length")
        body = json.loads(self.rfile.read(size).decode("utf-8"))
        check(body == {"model": model, "stream": False, "max_tokens": limit,
                       "messages": [{"role": "user", "content": "R08 same input"}]},
              "unexpected model, configuration or input")
        if index == 2:
            check(time.monotonic() >= server.resume, "early retry")
        if status == 200:
            message = {"role": "assistant", "content": value}
            answer = {"choices": [{"message": message, "finish_reason": "stop"}],
                      "usage": {"prompt_tokens": 7, "completion_tokens": 3, "total_tokens": 10}}
        else:
            answer = {"error": {"code": value, "message": "private-marker"}}
        data = json.dumps(answer).encode("utf-8")
        server.seen.append(status)
        self.send_response(status)
        if value == "rate_limit_exceeded":
            server.resume = time.monotonic() + 1
            self.send_header("Retry-After", "1")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class Loopback(socketserver.TCPServer):
    # 直接绑定字面地址，避免 HTTPServer 初始化时反查主机名。
    def get_request(self):
        self.connections += 1
        return super().get_request()

    def handle_error(self, request, client_address):
        self.failed = True
        print("R08 invalid request at connection", self.connections, file=sys.stderr)


def main(binary):
    with tempfile.TemporaryDirectory(prefix="r08-") as home, Loopback(("127.0.0.1", 0), Handler) as server:
        server.seen = []
        server.connections = 0
        server.failed = False
        worker = threading.Thread(target=server.serve_forever, args=(0.05,))
        worker.start()
        try:
            proc = subprocess.run([os.path.abspath(binary), str(server.server_address[1])],
                                  cwd=home, env={"HOME": home, "TMPDIR": home, "LC_ALL": "C"},
                                  timeout=25)
        finally:
            server.shutdown()
            worker.join()
        check(proc.returncode == 0, "host exited {}".format(proc.returncode))
        check(not server.failed and server.connections == 6, "connection count or handler failure")
        check(server.seen == [401, 429, 200, 429, 200, 200], "HTTP sequence")
        print("R08 loopback PASS requests=6 auth=1 rate_limit=1 quota=1 success=3")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: python3 -B provider.py ./provider")
    main(sys.argv[1])
