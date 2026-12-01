"""Exercise the production Swift worker against isolated SQLite and real loopback HTTP."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_local_embedding import FixtureServer, Handler, fake_key, model, server, wire_result


class ControlledEmbedding(Handler):
    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.observed.append((self.path, self.headers.get('Authorization'), payload))
        if payload['input'] == 'native delayed document':
            (self.server.root / 'arrived').touch()
            time.sleep(5)
        body = json.dumps(wire_result).encode()
        try:
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


with tempfile.TemporaryDirectory(prefix='dunlin-swift-index-') as directory, server() as other:
    with FixtureServer(('127.0.0.1', 0), ControlledEmbedding) as primary:
        primary.root = Path(directory)
        primary.observed = []
        thread = threading.Thread(target=primary.serve_forever, kwargs={'poll_interval': 0.02}, daemon=True)
        thread.start()
        try:
            subprocess.run([sys.argv[2], directory, str(primary.server_port), str(other.server_port)],
                           timeout=25, check=True)
            assert primary.observed == [
                ('/v1/embeddings', 'Bearer ' + fake_key.decode(),
                 dict(model=model.decode(), input=text, encoding_format='float'))
                for text in ('native first document', 'native delayed document')
            ]
            assert not other.observed
        finally:
            primary.shutdown()
            thread.join()
print('PASS exactly two synthetic requests, with no request or credential sent to the replacement target')
