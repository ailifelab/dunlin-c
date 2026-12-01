"""Drive the shared curl implementation against a quiet loopback HTTP peer."""
import http.server
import pathlib
import subprocess
import sys
import threading
import time

requests = []


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        requests.append(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/cancel":
            time.sleep(1.1)
        try:
            self.send_response(200)
            self.send_header("Content-Length", "2")
            self.end_headers()
            self.wfile.write(b"ok")
        except (BrokenPipeError, ConnectionResetError):
            pass


with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
    worker = threading.Thread(target=peer.serve_forever)
    worker.start()
    try:
        binary = str(pathlib.Path(sys.argv[1]).resolve())
        endpoint = f"http://127.0.0.1:{peer.server_port}"
        subprocess.run([binary, endpoint + "/cancel", "1"], check=True, timeout=4)
        subprocess.run([binary, endpoint + "/complete", "0"], check=True, timeout=4)
        assert requests == [b"fixture", b"fixture"], requests
        print("PASS quiet-peer cancellation and separate completed request, without replay")
    finally:
        peer.shutdown()
        worker.join()
