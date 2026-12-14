"""macOS real desktop turn with competing retry and quota headers."""
import http.server, json, os, tempfile, threading, time
from desktop_live_permissions import lib, execute, Hooks, EventHook, CancelHook, ApproveHook

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_): pass
    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        calls.append(time.monotonic())
        self.send_response(429)
        self.send_header("Retry-After", "0.06")
        for prefix, minutes, used in windows:
            for name, value in (("window-minutes",minutes),("used-percent",used),("reset-at",reset)):
                self.send_header(f"x-codex-{prefix}-{name}", str(value))
        data = b'{}' if windows else b'{"error":{"type":"usage_limit_reached","resets_in_seconds":600,"message":"private sample"}}'
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

with http.server.ThreadingHTTPServer(("127.0.0.1",0),Peer) as server:
    threading.Thread(target=server.serve_forever,daemon=True).start()
    for short, week in [(23.5,100),(100,40),(100,100),(None,None)]:
        windows = [] if short is None else [("primary",300,short),("secondary",10080,week)]
        reset = int(time.time())+900
        calls,events=[],[]
        with tempfile.TemporaryDirectory() as root:
            owner=lib.dc_open(os.fsencode(root))
            assert owner and lib.dc_add_chat(owner,b"week",b"Week",b"")
            cfg=dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",model="fixture",
                     protocol="chat",stream=False,desktop_tools="noTools")
            hooks=Hooks(None,EventHook(lambda _,k,v:events.append((k,v))),ApproveHook(),CancelHook())
            result=execute(owner,b"week",json.dumps(cfg).encode(),b"week",hooks)
            lib.dc_close(owner)
            retries=sum(k==b"model.retry.scheduled" for k,_ in events)
            print("used",short,week,"requests",len(calls),"retries",retries,result["text"],flush=True)
            assert len(calls)==1 and retries==0 and "quota exhausted" in result["text"]
            rows=[json.loads(v) for k,v in events if k==b"model.quota"]
            if not windows:
                assert not rows and (b"model.retry_after_ms",b"600000") in events
                assert all(b"private sample" not in v for k,v in events)
                continue
            assert len(rows)==1 and [w["remainingPercent"] for w in rows[0]]==[100-short,100-week]
            assert all(w["resetEpoch"]==reset for w in rows[0])
    server.shutdown()
