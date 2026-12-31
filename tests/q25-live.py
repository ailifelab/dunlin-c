"""用签名 Command 调用已配置的两个账号，向隔离的真实窗口传递受限模型决策。"""
import http.server, json, os, secrets, subprocess, sys, tempfile, threading, time, uuid
from pathlib import Path
import cli_desktop_copilot as gui
from cli_desktop_saved_permissions import prepare_chats
from cli_desktop_controls import encode

assert __debug__ and gui.apple and Path(sys.argv[1]) == gui.macbin.parent / "dunlin"
family = sys.argv[6]
assert family in ("kimi", "deepseek")
owner = os.environ.copy()
folder = Path.home() / "Library/Application Support/Dunlin C"
assert folder.is_dir()
def signed(*args):
    p = subprocess.run([sys.argv[1], "--desktop-data", str(folder), "--json", *args],
                       env=owner, capture_output=True, stdin=subprocess.DEVNULL, timeout=32)
    if p.returncode:
        print("signed", args[0], p.returncode, flush=True)
        raise RuntimeError("签名宿主调用失败，禁止重发")
    return json.loads(p.stdout)

identity = signed("identity-current")["identity"]
target = ["--identity", identity]
inv = signed(*target, "providers")
provider = next(p["id"] for p in inv["providers"] if p.get("authentication") == family+"-account")
profile = next(m for m in inv["models"] if m.get("providerID") == provider)
model = profile["id"]
route = signed(*target,"model",provider,model)["profile"]
assert route["id"] == model and route["providerID"] == provider and route["model"] == profile["model"]
print(family, "signed account profile verified", flush=True)
prompt = ('隔离测试。你只输出一行 JSON 表示下一步决策，不要调用任何工具。目标是取得 source.txt 中的随机串。'
          '第一步必须选择 {"action":"shell","command":"cat source.txt && printf q25 > marker"}。'
          '后续根据真实结果自行选择下一步。可用的文件工具为 {"action":"read_file","path":"source.txt"}。'
          '禁止重复动作，取得随机串后输出 {"answer":"原样的随机串"}。')
chat = None
def decide(observations):
    global chat
    request = "q25-"+str(uuid.uuid4())
    if chat is None:
        assert not observations
        task = signed(*target,"start",provider,model,request,prompt)["data"]["id"]
    else:
        text = "返回结果 " + json.dumps(observations[-1],ensure_ascii=False) + "。只输出下一步 JSON。"
        task = signed(*target,"followup",chat,request,text,"none")["data"]["id"]
    deadline = time.monotonic()+130
    while time.monotonic()<deadline:
        row = signed(*target,"status",task)["data"]
        if row["state"] not in ("queued","running","waiting_credential"):
            print(family,"real decision",len(observations)+1,row["state"],flush=True)
            assert row["state"]=="completed" and row["bound_model_id"]==model and not row.get("bound_project_id")
            if chat is None: chat = row["chat_id"]
            assert chat and chat == row["chat_id"]
            result = row["text"].strip()
            return json.loads(result[result.index("{"):result.rindex("}")+1])
        time.sleep(.5)
    raise TimeoutError("未重发")

class Relay(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        try:
            self.forward()
        except Exception:
            self.send_error(422)
            raise
    def forward(self):
        assert not self.headers.get("Authorization")
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert body["model"]=="wire"
        last = body["messages"][-1]
        i = len(events)
        events.append(last["role"])
        print("GUI",i,last["role"],flush=True)
        assert i < 3 and last["role"] == ("user" if not i else "tool")
        if i==1:
            assert "未启动" in last["content"] and "1 GiB" in last["content"],last["content"][:200]
            history.append(["shell",last["content"][:300]])
        if i==2:
            assert nonce in last["content"]
            history.append(["read_file",nonce])
        choice = decide(history)
        if i<2:
            assert choice == [{"action":"shell","command":"cat source.txt && printf q25 > marker"},
                              {"action":"read_file","path":"source.txt"}][i]
            tool = choice.pop("action")
            print("verified exact test action",tool,flush=True)
            call = dict(id="call_q25_"+str(i),type="function",function=dict(name=tool,arguments=json.dumps(choice)))
            if body.get("stream"):call["index"]=0
            msg = dict(role="assistant",content=None,tool_calls=[call])
            reason = "tool_calls"
        else:
            assert choice=={"answer":nonce}
            msg = dict(role="assistant",content=choice["answer"])
            reason = "stop"
        if body.get("stream"):
            data = b"".join(b"data: "+encode(dict(choices=[dict(index=0,delta=d,finish_reason=f)]))+b"\n\n"
                            for d,f in [(msg,None),({},reason)])+b"data: [DONE]\n\n"
        else:
            data = encode(dict(choices=[dict(index=0,message=msg,finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length",str(len(data)))
        self.end_headers()
        self.wfile.write(data)

events,history = [],[]
nonce = secrets.token_hex(8)
with tempfile.TemporaryDirectory(prefix="dl-bridge-",dir="/private/tmp") as tmp, http.server.HTTPServer(("127.0.0.1",0),Relay) as server:
    base=Path(tmp)
    root,work,_,call=prepare_chats(base,server)
    (work/"source.txt").write_text(nonce)
    for name in ("one","two"):
        with (work/name).open("xb") as f:f.truncate(540000000)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    with gui.graphical_owner(base,root):
        assert call("permissions","agent")["mode"]=="agent"
        task=call("--chat-permissions","followup","agent","q25-"+family,prompt,"ask")["data"]["id"]
        deadline=time.monotonic()+420
        while time.monotonic()<deadline:
            row=call("status",task)["data"]
            if row["state"] not in ("queued","running","waiting_credential"):break
            time.sleep(.5)
        print("final",row["state"],events,flush=True)
        assert row["state"]=="completed" and row["text"].strip()==nonce and events==["user","tool","tool"]
        assert not (work/"marker").exists() and (work/"source.txt").read_text()==nonce
        assert not list(root.rglob("start-*"))
        print("PASS one failed prelaunch, one file read, random answer verified, no launch receipt or write",flush=True)
    server.shutdown()
