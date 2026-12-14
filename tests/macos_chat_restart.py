"""Two real WorkspaceStore processes, private state, no user keys or tool approvals."""
from desktop_live_goal_permissions import SDK, seed, ModelServer, wire
from http.server import BaseHTTPRequestHandler
from pathlib import Path
import json, subprocess, sys, tempfile, threading

class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_): pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        import time
        self.server.received = time.time()
        self.server.calls.append(body)
        stream = body.get("stream")
        if len(self.server.calls) == 1:
            code = 429
            data = wire(dict(error=dict(code="insufficient_quota" if self.server.quota else "rate_limit_exceeded")))
        elif self.server.reject:
            code = 400
            data = wire(dict(error=dict(code="fixture")))
        else:
            code = 200
            answer = dict(role="assistant", content="settled")
            if stream:
                data = b"data: " + wire(dict(choices=[dict(index=0, delta=answer, finish_reason="stop")])) + b"\n\ndata: [DONE]\n\n"
            else:
                data = wire(dict(choices=[dict(message=answer, finish_reason="stop")]))
        self.send_response(code)
        if code == 429: self.send_header("Retry-After", "2")
        self.send_header("Content-Type", "text/event-stream" if stream and code == 200 else "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
        self.server.marker.touch()

subprocess.run([sys.argv[2],"timing"],check=True,timeout=10)
sdk = SDK(sys.argv[1])
for first, second in [("pauseWait","refreshOK"), ("pauseWait","refreshFail"), ("depleted","restored"), ("pauseWait","refill"), ("pause","manual"), ("quit","auto"), ("crash","auto"), ("quota","refill"), ("quota","switch"),
                      ("quit","identity"), ("quit","run"), ("quit","profile"), ("quit","workspaceRevision")]:
    with tempfile.TemporaryDirectory() as d, ModelServer(("127.0.0.1",0), Peer) as peer:
        root = Path(d).resolve()
        peer.reject = second == "refreshFail"
        peer.calls, peer.quota, peer.marker = [], first in ("quota","depleted","pauseWait"), root/"requested"
        state, identity = seed(sdk,root,dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1"),True)
        if second == "switch":
            owner = sdk.lib.dc_open(bytes(identity))
            base = f"http://127.0.0.1:{peer.server_port}"
            sdk.get(owner,"config.save",revision=1,providers=[],models=[
                dict(id="profile",name="Owned",model="fixture",endpoint=base+"/v1",protocolName="chat",maxOutput=256,authentication="none"),
                dict(id="alternate",name="Alternate",model="second",endpoint=base+"/alternate/v1",protocolName="chat",maxOutput=256,authentication="none")])
            sdk.lib.dc_close(owner)
        threading.Thread(target=peer.serve_forever,daemon=True).start()
        try:
            for number, mode in enumerate((first, second), 1):
                if mode == "restored":
                    marker, = identity.glob("restart-*.json")
                    deadline = json.loads(marker.read_bytes())["quota"]["checkAt"] + 978307200
                if mode in ("identity","run","profile","workspaceRevision"):
                    marker, = identity.glob("restart-*.json")
                    ticket = json.loads(marker.read_bytes())
                    ticket[mode] = 123456 if mode == "workspaceRevision" else "mismatch"
                    marker.write_text(json.dumps(ticket))
                    mode = "manual"
                proc = subprocess.run([sys.argv[2],mode,peer.marker,"--data-dir",state],timeout=28)
                assert proc.returncode == (79 if mode == "crash" else 0), (mode,proc.returncode,len(peer.calls))
                assert len(peer.calls) == number, (mode,len(peer.calls))
                assert sum(m["role"]=="user" and "restart fixture" in str(m["content"])
                           for m in peer.calls[-1]["messages"]) == 1
            if second == "restored": assert peer.received >= deadline
            if second == "switch": assert [r["model"] for r in peer.calls] == ["fixture","second"]
            assert not list(identity.glob("restart-*.json"))
            print("PASS",first,second,"exactly two requests",flush=True)
        finally:
            peer.shutdown()
