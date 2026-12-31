"""python3 -B stream.py /path/to/stream [第二个宿主 ...]"""
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
import subprocess
import sys
import tempfile
import threading


def delta(text=None):
    part = {} if text is None else {"content": text}
    choice = dict(index=0, delta=part, finish_reason="stop" if text is None else None)
    return b"data: " + json.dumps({"choices": [choice]}).encode("ascii") + b"\n\n"


class Peer(BaseHTTPRequestHandler):
    timeout = 5

    def log_message(self, *_):
        pass

    def do_POST(self):
        step = len(self.server.requests)
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append(raw)
        if (step >= 2 or self.path != "/v1/chat/completions" or
                self.headers.get("Accept") != "text/event-stream" or
                "Authorization" in self.headers):
            self.send_error(400)
            return
        prompt = ("R06-cancel", "R06-next")[step]
        expected = dict(model="r06", stream=True, messages=[dict(role="user", content=prompt)])
        request = json.loads(raw)
        if request != expected or request["stream"] is not True:
            self.send_error(400)
            return
        print("post={} input={} sha256={}".format(step + 1, prompt, hashlib.sha256(raw).hexdigest()),
              flush=True)
        body = (delta("R06-") + delta("complete") + delta() + b"data: [DONE]\n\n"
                if step else delta("R06-partial"))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        if step:
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()
        if not step:
            # 不发结束帧，也不主动断流。必须在模型超时之前看到客户端关闭连接。
            try:
                self.server.cancelled = self.connection.recv(1) == b""
            except ConnectionResetError:
                self.server.cancelled = True
        else:
            self.server.completed = True


def run(binary):
    print("host={}".format(binary), flush=True)
    with tempfile.TemporaryDirectory(prefix="r06-") as root, HTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.requests = []
        peer.cancelled = peer.completed = False
        worker = threading.Thread(target=peer.serve_forever, args=(0.05,))
        worker.start()
        try:
            env = dict(HOME=root, TMPDIR=root, NO_PROXY="*", no_proxy="*", LC_ALL="C")
            subprocess.run([os.path.abspath(binary), str(peer.server_port)], cwd=root,
                           env=env, timeout=16, check=True)
        finally:
            peer.shutdown()
            worker.join()
        if len(peer.requests) != 2 or not peer.cancelled or not peer.completed:
            raise RuntimeError("R06 missing cancellation, completion or unexpected POST count")
        print("PASS R06 posts=2 client_closed_before_done=1 same_session=1", flush=True)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for path in sys.argv[1:]:
        run(path)
