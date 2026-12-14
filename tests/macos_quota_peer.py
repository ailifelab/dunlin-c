"""macOS only, test-owned HTTP server, workspace and optional fresh UI process."""
from desktop_live_permissions import lib, execute, Hooks, EventHook, CancelHook, ApproveHook, decode
import os, sys, http.server, threading, json, time, subprocess, tempfile
from pathlib import Path

class Peer(http.server.BaseHTTPRequestHandler):
    calls=0
    def log_message(self,*_): pass
    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert "Authorization" not in self.headers
        Peer.calls+=1
        if Peer.calls==1:
            self.send_response(429)
            self.send_header("Retry-After","12" if native else "0.06")
            self.send_header("x-codex-primary-window-minutes","300")
            self.send_header("x-codex-primary-used-percent","23.5")
            self.send_header("x-codex-secondary-window-minutes","10080")
            self.send_header("x-codex-secondary-used-percent","64")
            self.send_header("x-codex-primary-reset-at","1800000000")
            wire=b'{"error":{"code":"rate_limit_exceeded"}}'
        else:
            self.send_response(200)
            self.send_header("x-codex-primary-window-minutes","300")
            self.send_header("x-codex-primary-used-percent","1000")
            self.send_header("x-codex-secondary-window-minutes","10080")
            self.send_header("x-codex-secondary-used-percent","1")
            self.send_header("x-codex-secondary-used-percent","2")
            message=dict(role="assistant",content="Quota test completed")
            if body.get("stream"):
                self.send_header("Content-Type","text/event-stream")
                wire=b"data: "+json.dumps(dict(choices=[dict(index=0,delta=message,finish_reason="stop")])).encode()+b"\n\ndata: [DONE]\n\n"
            else:
                wire=json.dumps(dict(choices=[dict(index=0,message=message,finish_reason="stop")])).encode()
        self.send_header("Content-Length",str(len(wire)))
        self.end_headers()
        self.wfile.write(wire)

native=len(sys.argv)>2
server=http.server.ThreadingHTTPServer(("127.0.0.1",0),Peer)
threading.Thread(target=server.serve_forever,daemon=True).start()
endpoint=f"http://127.0.0.1:{server.server_port}/v1"
with tempfile.TemporaryDirectory() as root:
    path=Path(root)
    data=path/"data"
    data.mkdir(mode=0o700)
    owner=lib.dc_open(os.fsencode(data))
    assert owner and lib.dc_add_chat(owner,b"quota",b"Quota fixture",b"")
    if not native:
        events=[]
        hooks=Hooks(None,EventHook(lambda _,key,body:events.append((key,body))),ApproveHook(),CancelHook())
        config=json.dumps(dict(base_url=endpoint,model="fixture",protocol="chat",stream=False,desktop_tools="noTools")).encode()
        result=execute(owner,b"quota",config,b"quota",hooks)
        lib.dc_close(owner)
        assert result["status"]=="completed" and Peer.calls==2,result
        quota=[json.loads(body) for key,body in events if key==b"model.quota"]
        assert quota==[[dict(window="timed",minutes=300,remainingPercent=76.5,resetEpoch=1800000000),
                        dict(window="timed",minutes=10080,remainingPercent=36)]],quota
        assert sum(key==b"model.retry.scheduled" for key,_ in events)==1
        print("PASS model.quota callback, 5h + weekly, duplicate and out-of-range rejected",quota)
    else:
        def send(op,**args):
            result=decode(lib.dc_workspace_request(owner,json.dumps(dict(op=op,**args)).encode()))
            assert result["ok"],result
        send("config.save",revision=0,providers=[],models=[dict(id="meter",name="Metered",endpoint=endpoint,
             model="fixture",protocolName="chat",authentication="none",maxOutput=128)])
        send("chats.update",id="quota",field="model",value="meter")
        lib.dc_close(owner)
        app=Path(sys.argv[2])
        exe=app/"Contents/MacOS/Dunlin Copilot"
        ax=Path(sys.argv[1]).parent/"ax"
        home=path/"home";home.mkdir()
        proc=subprocess.Popen([exe,"--data-dir",data],env=dict(HOME=str(home),CFFIXED_USER_HOME=str(home),
            TMPDIR=str(path),PATH="/usr/bin:/bin:/usr/sbin:/sbin",NO_PROXY="127.0.0.1"),stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        def action(*args):
            assert proc.poll() is None
            return subprocess.check_output([ax,str(proc.pid),*args],text=True,timeout=6)
        def wait(label):
            end=time.monotonic()+9
            while time.monotonic()<end:
                rows=action("dump").split(" AXMenuBar ")[0].splitlines()
                match=next((r for r in rows if label in r),None)
                if match:
                    print("PASS",match,flush=True)
                    return
                time.sleep(.2)
            print("AX rows",len(rows),[r[:110] for r in rows if any(k in r for k in ("quota","chat.","model.","限流","重试","剩余","Metered"))][:20])
            raise AssertionError(label)
        try:
            time.sleep(2)  # Allow LaunchServices to register the process before the AX identity check.
            wait("chat.row.quota")
            action("press","chat.row.quota")
            wait("chat.send")
            action("set","输入消息","test")
            action("press","chat.send")
            wait("秒后进行第")
            action("press","model.switch")
            wait("5 小时剩余")
            wait("7 天剩余")
            wait("设为下轮模型")
            action("press","取消")
            wait("5 秒后进行第 1 次重试")
            wait("Quota test completed")
            action("press","model.switch")
            wait("使用模型")
        finally:
            if proc.poll() is None: proc.terminate()
            proc.wait(timeout=8)
server.shutdown()
