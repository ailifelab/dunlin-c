"""Exercise the production Swift query adapter over a controlled loopback."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_local_embedding import FixtureServer, Handler, fake_key, model, server, wire_result


class Embedding(Handler):
    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.observed.append((self.path,self.headers.get('Authorization'),payload))
        if payload['input'] == 'delayed beacon':
            (self.server.root/'held').touch()
            time.sleep(4)
        status = 503 if len(self.server.observed) == 3 else 200
        body = json.dumps(wire_result).encode()
        try:
            self.send_response(status)
            self.send_header('Content-Type','application/json')
            self.send_header('Content-Length',str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


with tempfile.TemporaryDirectory(prefix='dunlin-swift-query-') as directory, server() as replacement:
    with FixtureServer(('127.0.0.1',0),Embedding) as primary:
        primary.root = Path(directory)
        primary.observed = []
        thread = threading.Thread(target=primary.serve_forever,kwargs={'poll_interval':0.02},daemon=True)
        thread.start()
        try:
            subprocess.run([sys.argv[2],directory,str(primary.server_port),str(replacement.server_port)],
                           timeout=20,check=True)
            assert primary.observed == [
                ('/v1/embeddings', token, dict(model=model.decode(),input=query,encoding_format='float'))
                for token, query in [('Bearer '+fake_key.decode(),'beacon'),
                                     (None,'delayed beacon'),(None,'beacon')]
            ], primary.observed
            assert not replacement.observed
        finally:
            primary.shutdown()
            thread.join()
print('PASS no use of a missing credential, no request after rebinding during vault lookup, HTTP fallback')
