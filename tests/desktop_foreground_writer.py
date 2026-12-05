"""Run the native Desktop writer fixture with disposable stores and a loopback model."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

exe, mode, root = sys.argv[1:4]
requests = []
class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass
    def do_POST(self):
        requests.append(self.path)
        self.rfile.read(int(self.headers["Content-Length"]))
        reply = json.dumps({"choices": [{"message": {"role": "assistant", "content": "fixture reply"},
                                         "finish_reason": "stop"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)

with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(dir=root) as stage:
            state, workspace, home = (Path(stage) / name for name in ("state", "workspace", "home"))
            for p in (state, workspace, home):
                p.mkdir(mode=0o700)
            env = dict(os.environ, HOME=str(home), TMPDIR=str(home))
            if len(sys.argv) > 4:
                env["DYLD_LIBRARY_PATH"] = sys.argv[4]
            command = [exe, mode, str(state), str(workspace), f"http://127.0.0.1:{server.server_port}/v1"]
            result = subprocess.run(command, env=env, timeout=30)
            print(json.dumps({"command":command, "exit":result.returncode, "model_requests":requests}))
    finally:
        server.shutdown()
        thread.join()
if mode in {"normal", "late-rollback-denied"}:
    assert requests == ["/v1/chat/completions"], requests
else:
    assert not requests
sys.exit(result.returncode)
