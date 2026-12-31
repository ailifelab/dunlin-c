"""仅替换发起请求的客户端，保留包内原始 owner 或新 SDK Swift 宿主。"""
from contextlib import contextmanager
from pathlib import Path
import sys,tempfile,http.server,threading
owner_cli=sys.argv.pop(4)
import pair as p
import cli_desktop_controls as controls
from cli_desktop_dialog import terminal

@contextmanager
def owner(base,root):
    old=controls.cli
    try:
        controls.cli=owner_cli
        with controls.running_owner(base,root):
            print('owner executable',owner_cli,'client',p.cli)
            controls.cli=old
            yield
    finally:
        controls.cli=old
p.running_owner=owner
with http.server.ThreadingHTTPServer(('127.0.0.1',0),p.Peer) as p.server:
    threading.Thread(target=p.server.serve_forever,daemon=True).start()
    for mode in ['cli','gui']:
        print('HOST',mode)
        with tempfile.TemporaryDirectory() as td:
            p.base=Path(td).resolve()
            p.root=p.base/'db'
            p.gui=mode=='gui'
            p.epoch=p.setup()
            p.originals()
    p.server.shutdown()
