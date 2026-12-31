"""One loopback POST per case. Never echo error content to the consumer."""
import http.server
import subprocess
import sys
import threading


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.rfile.read(int(self.headers["Content-Length"])) == b"{}"
        assert "Authorization" not in self.headers
        seen.append(self.path)
        if self.path.startswith("/early"):
            self.wfile.write(b"HTTP/1.1 103 Early Hints\r\nRetry-After: 90\r\n\r\n")
        self.send_response(status)
        for value in headers:
            self.send_header("Retry-After", value)
        self.send_header("Content-Length", str(len(body) + int(self.path == "/short")))
        self.end_headers()
        self.wfile.write(body)


seen = []
quota = b'{"error":{"code":"INSUFFICIENT_QUOTA","resets_in_seconds":600,"message":"private"}}'
cases = [
    ("quota", 429, ["0.06"], quota, "permanent", 600000),
    ("longer", 429, ["601"], quota, "permanent", 601000),
    ("burst", 429, ["0.0001"], b'{"error":{"code":"rate_limit_exceeded"}}', "rate_limit", 1),
    ("duplicate", 429, ["1", "51"], b"{}", "rate_limit", 0),
    ("combined", 429, ["2, 52"], b"{}", "rate_limit", 0),
    ("early", 429, [], b"{}", "rate_limit", 0),
    ("early-final", 503, ["0.125"], b"{}", "server", 125),
    ("saturated", 503, ["18446744073709552"], b"{}", "server", 2**64-1),
    ("long-number", 429, ["0" * 128 + "2"], b"{}", "rate_limit", 2000),
    ("auth", 401, ["2"], quota, "auth", 0),
    ("short", 429, [], quota, "rate_limit", 0),
    ("oversized", 429, [], quota + b" " * 4096, "rate_limit", 0),
    ("ambiguous", 429, [], b'{"error":{"code":"insufficient_quota","code":"other"}}', "rate_limit", 0),
]
errors = []
with http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        for name, status, headers, body, kind, delay in cases:
            path = "/" + name
            url = "http://127.0.0.1:{}{}".format(server.server_port, path)
            fields = subprocess.check_output([sys.argv[1], url]).decode().split()
            print(name, *fields, flush=True)
            # Existing macOS ABI value of DUNLIN_HTTP_QUOTA_EXHAUSTED.
            if fields[:3] != [str(status), kind, str(delay)] or (fields[3] == "7") != (kind == "permanent"):
                errors.append(name)
    finally:
        server.shutdown()
assert seen == ["/" + case[0] for case in cases], seen
assert not errors, errors
print("PASS bounded quota, single final Retry-After, no error body, no replay")
