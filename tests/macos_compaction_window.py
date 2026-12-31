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
import desktop_fixture_sqlite as sqlite3
prompt='只输出一行 JSON，提取标记。格式 {"facts":[{"label":"Code","value":"标记原值"}]}。Code: '
chat = None
def decide(observations):
    global chat
    request = "q26-"+str(uuid.uuid4())
    if chat is None:
        assert not observations
        task = signed(*target,"start",provider,model,request,prompt+nonce)["data"]["id"]
    else:
        text = "返回结果 " + json.dumps(observations[-1],ensure_ascii=False) + "。请返回刚才的 Code，只输出一个键为 answer 的 JSON 对象。"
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
        summary=last["content"].startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:")
        print("window request summary",summary)
        assert events==([] if summary else [True]) and nonce in json.dumps(body["messages"])
        events.append(summary)
        start=time.monotonic()
        choice=decide(history)
        if summary:
            assert choice["facts"][0]["value"]==nonce
            history.append(choice)
            time.sleep(max(0,11.2-(time.monotonic()-start)))
            text=json.dumps(choice)
        else:
            assert choice["answer"]==nonce
            text=nonce
        msg=dict(role="assistant",content=text)
        reason="stop"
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
    db=root/"conversations.sqlite"
    rows=[]
    for n in range(4):
        rows.extend([dict(role="user",content="Code: "+nonce+"\n"+("context example %d. "%n)*3200),
                     dict(role="assistant",content="noted")])
    with sqlite3.connect(db) as sql:
        assert sql.execute("UPDATE chats SET state=? WHERE id='agent'",(json.dumps(dict(version=1,messages=rows,active=False,rounds=0)),)).rowcount==1
    threading.Thread(target=server.serve_forever,daemon=True).start()
    with gui.graphical_owner(base,root) as proc:
        def ax(*args):
            return subprocess.check_output([sys.argv[7],str(proc.pid),gui.app,root,*args],timeout=15)
        time.sleep(2)
        nodes=json.loads(ax("list"))
        if not any(n.get("id")=="chat.row.agent" for n in nodes):
            print([n["id"] for n in nodes if n.get("id","").startswith(("chat.row","project."))])
        ax("press","chat.row.agent")
        time.sleep(1)
        ax("fill","chat.input","Return Code exactly.")
        time.sleep(.5)
        ax("press","chat.send")
        deadline=time.monotonic()+90
        visible=False
        while time.monotonic()<deadline:
            time.sleep(1)
            if not events and deadline-time.monotonic()<80:break
            nodes=json.loads(ax("list"))
            active=any(n.get("id")=="chat.context.compacting" for n in nodes)
            visible |= active
            if any(n.get("v")==nonce for n in nodes) and not active:break
        print("events",events,"visible progress",visible)
        assert events==[True,False] and visible and not active and any(n.get("v")==nonce for n in nodes)
    with sqlite3.connect(db) as sql:
        state=json.loads(sql.execute("SELECT state FROM chats WHERE id='agent'").fetchone()[0])
        assert not state["active"] and state["messages"][-1]["content"]==nonce
        assert [m["content"] for m in state["messages"][:-2]]==[m["content"] for m in rows]
        assert sql.execute("SELECT count(*) FROM tool_records").fetchone()==(0,)
    server.shutdown()
    print("PASS slow summary, one final answer, original history preserved, no tools")
