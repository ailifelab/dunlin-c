"""跨进程轮流打开同一私有桌面库，测试数据和本机响应均为合成。"""
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
from contextlib import contextmanager

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'q22-excerpt'))
import excerpt
from excerpt import kb

base = Path.cwd()
assert sys.platform == 'darwin' and sys.flags.isolated and __debug__
assert base.parent.parent.name == 'excerpt' and os.environ['HOME'] == str(base/'home')
root = kb.seed(base)


def cli(*args, tty=False, **opts):
    print('TTY' if tty else 'CLI', args, opts)
    result = (kb.terminal if tty else kb.invoke)(root, *args, **opts)
    print(result)
    return result


def node(item):
    with kb.store(root) as db:
        assert kb.sdk.dc_bind_identity(db, b'local')
        return kb.request(kb.sdk.dc_identity_knowledge_call, db, "graph.get", id=item)


def gui(cmd, arg='', *, auth='', reject=False, **fields):
    if 'node' in fields:
        fields['node'] = json.dumps(fields['node'], ensure_ascii=False)
    print('Swift', cmd, arg, {k:v if len(v)<5000 else f'{len(v.encode())} bytes' for k,v in fields.items()})
    p = subprocess.run([sys.argv[3]], env=dict(os.environ, **({'Q23_FAKE': auth} if auth else {})),
                       input=json.dumps(dict(cmd=cmd, arg=arg, **fields)), text=True, stdout=subprocess.PIPE,
                       check=True, timeout=16)
    print(p.stdout.strip())
    result = json.loads(p.stdout)
    assert bool(result.get("error")) == reject
    return result


class Wire(kb.EmbeddingStub):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        event = (self.path, self.headers.get("Authorization"), body)
        self.server.received.append(event)
        print("WIRE", event, self.server.status, self.server.dims)
        data = json.dumps(dict(model="fixture", data=[dict(index=0, embedding=[1.] * self.server.dims)])).encode()
        self.send_response(self.server.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


@contextmanager
def endpoint():
    with kb.http.server.HTTPServer(("127.0.0.1", 0), Wire) as s:
        s.received, s.status, s.dims = [], 200, 2
        worker = threading.Thread(target=s.serve_forever, daemon=True)
        worker.start()
        try:
            yield s
        finally:
            s.shutdown()
            worker.join(5)
