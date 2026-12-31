"""Isolated macOS native desktop host with an HTTP peer and a killed worker."""
from desktop_live_permissions import (lib, bind, P, S, I, decode, request, write, execute, Hooks,
                                      EventHook, ApproveHook, CancelHook, library)
import ctypes as C
import hashlib, http.server, json, os, sqlite3, subprocess, sys, tempfile, threading, time
from pathlib import Path

bind("dc_chat_fork", [P,S,S,S,C.c_int64,I,P,P], P)
bind("dc_retry_chat_turn", [P,S,S,S,P,S], P)
bind("json_object_put", [P], I)
peer_calls = []
prompts = []
events = []
stop = []

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_): pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = request["messages"]
        peer_calls.append(messages)
        n = len(peer_calls)
        code, delay, call = 200, None, None
        if case == "resume":
            if n == 1: call = write("effect.txt")
            elif n == 2: code, delay = 429, "0.05"
            elif n == 3:
                call = "patch_file", dict(path="public/index.html", old_text="before", new_text="after",
                                          expected_sha256=hashlib.sha256(b"before").hexdigest())
        elif case == "batch" and n <= 20:
            call = write(f"d{n%2}/{n}.txt")
        elif case in ("read","empty","exact","partial","negative","missing","past","past-empty") and n == 1:
            call = "read", dict(file_path="missing.txt" if case=="missing" else "public/index.html",
                                offset={"exact":2,"partial":1,"negative":-1,"past":500,"past-empty":500}.get(case,1),limit=1)
        elif case in ("pause-tools","missing-receipt") and n==1: call=write("once.txt")
        elif (case in ("pause-tools","missing-receipt") and n==2) or (case=="pause" and n==1): code,delay=429,"30"
        elif case=="exhaust" and n==5: call=write("continued.txt")
        elif case == "exhaust" and n == 1: call = write("once.txt")
        elif case in ("refill","quota","exhaust","off","cancel","long","default") and (n == 1 or (case == "exhaust" and n<=4)):
            code = 429
            delay = "30" if case in ("cancel","long") else None
        message = dict(role="assistant", content="done")
        if call:
            assert call[0] in {tool["function"]["name"] for tool in request["tools"]}, call[0]
            message.update(content=None, tool_calls=[dict(id=f"step-{n}",type="function",
                function=dict(name=call[0],arguments=json.dumps(call[1])))])
        data = dict(choices=[dict(message=message,finish_reason="tool_calls" if call else "stop")])
        if code == 429: data = dict(error=dict(code="insufficient_quota" if case in ("quota","refill") else "rate_limit_exceeded"))
        body = json.dumps(data).encode()
        self.send_response(code)
        if delay: self.send_header("Retry-After", delay)
        self.send_header("Content-Type","application/json")
        self.send_header("Content-Length",str(len(body)))
        self.end_headers()
        self.wfile.write(body)

def event(_, name, body):
    if name == b"model.retry.scheduled":
        events.append(json.loads(body))
        if case in ("pause","pause-tools","missing-receipt","cancel"): stop.append(time.monotonic()+.12)
        if child: os._exit(79)

def turn(owner, config, prompt):
    worker = lib.dc_open_chat_worker(owner,b"parent")
    assert worker
    hooks = Hooks(None, EventHook(event), ApproveHook(lambda _,name,args: prompts.append(name) or 0),
                  CancelHook(lambda _: bool(stop and time.monotonic() >= stop[0])))
    control = lib.dc_live_permissions_open() if prompt else None
    try: return execute(worker,b"parent",config,prompt,hooks,control)
    finally:
        if control: lib.dc_live_permissions_close(control)
        lib.dc_close(worker)

child = sys.argv[2] == "child"
if child:
    case = "resume"
    print(turn(lib.dc_open(os.fsencode(sys.argv[3])),sys.argv[4].encode(),b"resume"))
    sys.exit(77)

def check(root):
    work, state = root/"work", root/"state"
    state.mkdir(mode=0o700)
    work.mkdir()
    for d in ("d0","d1","public"): (work/d).mkdir()
    page = work/"public/index.html"
    page.write_text({"empty":"","past-empty":"","exact":"a\nb","partial":"a\nb\n"}.get(case,"before"))
    owner = lib.dc_open(os.fsencode(state))
    assert owner and lib.dc_add_chat(owner,b"parent",b"Parent",os.fsencode(work))
    assert request(owner,"permissions.set","parent",mode="agent")["ok"]
    cfg = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",model="fixture",protocol="chat",
               stream=False,desktop_tools="ask",desktop_retry_policy="normal",max_rounds=32)
    # 这些固定提案专门验证旧版 read、write_file 和 patch_file 的回执与恢复边界。
    if case in ("resume","batch","read","empty","exact","partial","negative","missing","past","past-empty",
                "pause-tools","missing-receipt","exhaust"):
        cfg["desktop_file_profile"]="dsh-rc3"
    if case=="default": del cfg["desktop_retry_policy"]
    if case=="off":
        common=dict(endpoint=cfg["base_url"],protocolName="chat",authentication="none")
        saved=decode(lib.dc_workspace_request(owner,json.dumps(dict(op="config.save",revision=0,
            providers=[dict(common,id="p",name="peer",retryPolicy="off")],
            models=[dict(common,id="m",name="fixture",providerID="p",model="fixture",maxOutput=128)])).encode()))
        assert saved["ok"],saved
        model=decode(lib.dc_workspace_request(owner,json.dumps(dict(op="config.model",id="m",
            revision=saved["data"]["revision"])).encode()))
        assert model["data"]["desktop_retry_policy"]=="off"
        cfg=dict(model["data"],stream=False,desktop_tools="ask")
    if case=="exhaust": cfg["desktop_retry_policy"]=dict(mode="normal",maxRetries=2,
        backoff=dict(initialDelayMs=10,maxDelayMs=40,jitterRatio=0))
    config=json.dumps(cfg).encode()
    prompt=case.encode()
    if case=="resume":
        lib.dc_close(owner)
        proc=subprocess.run([sys.executable,"-B",__file__,library,"child",str(state),config.decode()],timeout=20)
        assert proc.returncode==79,proc.returncode
        saved=(work/"effect.txt").stat()
        owner=lib.dc_open(os.fsencode(state))
        cold=request(owner,"chat.outcomes","parent")["data"][-1]
        assert cold["resumeRun"] and not cold.get("requiresRecovery"),cold
        prompt=None
    start=time.monotonic()
    result=turn(owner,config,prompt)
    elapsed=time.monotonic()-start
    print(case,result["status"],len(peer_calls),prompts,events,round(elapsed,2),flush=True)
    assert not prompts
    if case in ("pause","pause-tools","missing-receipt","refill"):
        assert result["status"]==("failed" if case=="refill" else "cancelled"),result
        lib.dc_close(owner)
        if case=="missing-receipt":
            with sqlite3.connect(state/"conversations.sqlite") as db:
                assert db.execute("DELETE FROM tool_records WHERE chat='parent'").rowcount==1
        owner=lib.dc_open(os.fsencode(state))
        outcome=request(owner,"chat.outcomes","parent")["data"][-1]
        print("restart",outcome,flush=True)
        if case=="missing-receipt":
            assert outcome["retryBlocked"]=="tool_receipts" and not outcome.get("retryRun")
            lib.dc_close(owner)
            return
        assert outcome["retryRun"]==result["retryRun"]
        if case=="pause-tools": previous=(work/"once.txt").stat()
        hooks=Hooks(None,EventHook(event),ApproveHook(lambda _,name,args: prompts.append(name) or 0),CancelHook())
        resumed=decode(lib.dc_retry_chat_turn(owner,b"parent",config,outcome["retryRun"].encode(),C.byref(hooks),b""))
        assert resumed["status"]=="completed" and not prompts,resumed
        assert any(m["role"]=="user" and case in str(m["content"]) for m in peer_calls[-1])
        if case=="pause-tools": assert previous.st_mtime_ns==(work/"once.txt").stat().st_mtime_ns
        lib.dc_close(owner)
        return
    if case=="fork":
        obj=lib.dc_chat_fork(owner,b"parent",b"branch",None,-2,0,None,None)
        assert obj
        lib.json_object_put(obj)
        assert request(owner,"permissions.get","branch")["data"]["mode"]=="agent"
        assert request(owner,"permissions.set","parent",mode="request")["ok"]
        assert request(owner,"permissions.get","branch")["data"]["mode"]=="agent"
    if case=="exhaust":
        assert len(peer_calls)==4 and [row["delay_ms"] for row in events]==[10,20]
        assert "retryRun" in result,result
        previous=(work/"once.txt").stat()
        hooks=Hooks(None,EventHook(event),ApproveHook(lambda _,name,args: prompts.append(name) or 0),CancelHook())
        resumed=decode(lib.dc_retry_chat_turn(owner,b"parent",config,result["retryRun"].encode(),C.byref(hooks),b""))
        print("retry",resumed,len(peer_calls),prompts,flush=True)
        assert resumed["status"]=="completed" and len(peer_calls)==6 and not prompts
        assert (work/"continued.txt").read_text()=="owned:continued.txt"
        assert previous.st_mtime_ns==(work/"once.txt").stat().st_mtime_ns
    lib.dc_close(owner)
    if case=="quota": assert "quota exhausted" in result["text"],result
    if case in ("quota","off","cancel","long","default","exhaust"):
        with sqlite3.connect(state/"trajectory.sqlite") as db:
            facts=[json.loads(r[0]) for r in db.execute("SELECT body FROM events WHERE kind='model.transport' AND json_extract(body,'$.httpStatus')=429")]
            assert facts and facts[0]["retryEnabled"]==(case!="off"),facts
            assert facts[0]["retrySource"]==("default" if case=="default" else "configured")
            assert facts[0]["rateLimitMaxMs"]==(40 if case=="exhaust" else 60000)
    if case in ("quota","off","exhaust"):
        assert result["status"]=="failed" and len(peer_calls)==(6 if case=="exhaust" else 1) and "429" in result["text"],result
        if case=="exhaust":
            with sqlite3.connect(state/"conversations.sqlite") as db:
                checkpoint=json.loads(db.execute("SELECT state FROM chats WHERE id='parent'").fetchone()[0])
            assert len([m for m in checkpoint["messages"] if m["role"]=="tool" and m["tool_call_id"]=="step-1"])==1
            assert (work/"once.txt").read_text()=="owned:once.txt"
        return
    if case=="cancel":
        assert result["status"]=="cancelled" and elapsed<3 and len(peer_calls)==1 and events[0]["delay_ms"]==30000
        return
    assert result["status"]=="completed",result
    if case=="long": assert events[0]["rateLimited"] and len(peer_calls)==2 and elapsed>=30 and events[0]["delay_ms"]==30000
    if case=="default": assert len(peer_calls)==2 and 450<=events[0]["delay_ms"]<=550
    if case=="resume":
        assert len(peer_calls)==4 and peer_calls[1]==peer_calls[2] and page.read_text()=="after"
        assert (work/"effect.txt").stat().st_mtime_ns==saved.st_mtime_ns
    if case=="batch":
        for n in range(1,21): assert (work/f"d{n%2}/{n}.txt").read_text()==f"owned:d{n%2}/{n}.txt"
    if case in ("past","past-empty"):
        assert peer_calls[1][-1]["content"]=="line offset exceeds file length",peer_calls[1][-1]
    if case in ("negative","missing"):
        receipt=peer_calls[1][-1]["content"]
        assert "eof" not in receipt and ("offset" if case=="negative" else "missing") in receipt
    if case in ("read","empty","exact","partial"):
        print(peer_calls[1][-1],flush=True)
        data=json.loads(peer_calls[1][-1]["content"])
        assert data["totalLines"]=={"read":1,"empty":0,"exact":2,"partial":2}[case]
        assert len(data["lines"])==(1 if case in ("read","exact","partial") else 0)
        if case=="read": assert data["lines"]==[dict(number=1,text="before")]
        assert data["eof"]==(case!="partial") and data["truncated"]==(case=="partial")
        assert data["nextOffset"]==(2 if case=="partial" else None)
    if case in ("batch","resume"):
        with sqlite3.connect(state/"conversations.sqlite") as db:
            approvals=db.execute("SELECT risk,via FROM grant_risk_v2").fetchall()
            assert approvals==[("workspace-write","host_policy")]*(20 if case=="batch" else 2),approvals
        with sqlite3.connect(state/"trajectory.sqlite") as db:
            audit=[json.loads(row[0]) for row in db.execute("SELECT body FROM events WHERE kind='approval.envelope' ORDER BY rowid")]
            assert audit[-1]["mode"]=="agent" and audit[-1]["recovered"]==(case=="resume") and not audit[-1]["forcedReview"],audit[-1]

server=http.server.ThreadingHTTPServer(("127.0.0.1",0),Peer)
threading.Thread(target=server.serve_forever,daemon=True).start()
failed=[]
for case in sys.argv[2:]:
    peer_calls.clear(); prompts.clear(); events.clear(); stop.clear()
    with tempfile.TemporaryDirectory() as tmp:
        try: check(Path(tmp))
        except Exception:
            import traceback
            traceback.print_exc()
            failed.append(case)
server.shutdown()
assert not failed,failed
