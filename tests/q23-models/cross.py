"""相同数据根先后交给包内 CLI 和独立 Swift 宿主，按请求记录副作用。"""
from pathlib import Path
import http.server, threading, os, subprocess, sys, json, pty, select
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_pricing as q
m=q.m
base=Path(sys.argv[3])
def gui(root,scenario,*extra):
    print("HOST",scenario)
    proc=subprocess.run([base/"host",root,scenario,*extra],cwd=base,timeout=60,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    print(proc.stdout.decode(errors="replace"),end="")
    proc.check_returncode()
    failed.extend(line for line in proc.stdout.decode().splitlines() if line.startswith("FAIL "))
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_GET(self):
        print("GET",self.path,"credential",bool(self.headers.get("Authorization")))
        assert "Authorization" not in self.headers
        calls.append(self.path)
        if mode=="inventory":
            rows=[dict(id="fixture",context_window=65536,max_output_tokens=2048)]+[dict(id="remote"+str(i),context_window=8192) for i in range(1,19)]
            body=dict(data=rows[:9],has_more=True,last_id="remote8") if self.path=="/v1/models" else dict(data=rows[8:])
        else:
            body=dict(data=[dict(id="independent",context_window=65536,input_token_limit=32768,max_output_tokens=2048)])
        data=m.encode(body)
        self.send_response(503 if mode=="outage" else 200)
        self.send_header("Content-Length",str(len(data)))
        self.send_header("Content-Type","application/json")
        self.end_headers()
        self.wfile.write(data)
    def do_POST(self):
        calls.append("POST")
        self.send_error(405)
calls=[]
failed=[]
with http.server.HTTPServer(("127.0.0.1",0),Peer) as server:
    worker=threading.Thread(target=server.serve_forever,daemon=True)
    worker.start()
    root=base/"settings"
    before=m.seed(root,"http://127.0.0.1:%d/v1"%server.server_port)
    with m.writer(root) as (_,db):
        assert m.sdk.dc_bind_identity(db,b"local")
    mode="inventory"
    gui(root,"edit")
    assert calls==["/v1/models","/v1/models?after=remote8"]
    state=m.registry(root)
    assert state["models"][:2]==before["models"][:2]
    assert len([x for x in state["models"] if x.get("providerID")=="localapi" and x["maxOutput"]==256])==19
    print("PASS E01/E02 CLI 读回 Swift 批量项",m.call(root,"profile-provider","localapi"))
    page=m.call(root,"models","16","8")
    assert not page["has_more"] and len(page["models"])==6 and page["models"][-1]["model"]=="remote18"
    print("PASS E01 包内 CLI 第三页与 Swift 相同",len(page["models"]),page["models"][-1]["model"])
    rev=state["revision"]
    m.call(root,"model-update","solo","deploymentLimit","32768","outputLimit","2048","contextBudget","16384",rev=rev)
    rev+=1
    print("E01 declared",m.call(root,"profile-capabilities","solo"))
    mode="solo"
    for arg,code in [("model:f",69),("model:absent",69),("model:solo",0)]:
        out=m.call(root,"discover",arg,rev=rev,code=code)
        print("E04 discover",arg,code,out)
    assert len(calls)==3 and out["modelID"]=="solo" and out["models"][0]["id"]=="independent"
    gui(root,"probe")
    facts=m.call(root,"profile-capabilities","solo")["profile"]
    print("E04 CLI cross",facts)
    assert facts["serviceObserved"] and facts["deploymentConfirmed"]
    mode="outage"
    gui(root,"outage")
    gui(root,"rotate")
    facts=m.call(root,"profile-capabilities","solo")["profile"]
    print("E04 CLI after",facts)
    assert not facts["deploymentConfirmed"] and not facts["serviceObserved"] and len(calls)==6
    server.shutdown()
    worker.join()
# 从现有静态导入回归取完全相同的输入，避免手写不同导入格式。
import ast, ctypes as C, time, hashlib
from contextlib import closing
def switching():
    root=base/"switching"
    before=m.seed(root)
    fn=next(n for n in ast.parse(Path(m.__file__).read_text()).body if isinstance(n,ast.FunctionDef) and n.name=="stdin_and_import")
    source=next(n.value for n in ast.walk(fn) if isinstance(n,ast.Constant) and isinstance(n.value,bytes) and n.value.startswith(b"providers:"))
    (base/"import.yaml").write_bytes(source)
    m.sdk.dc_transcript_restore.argtypes=[m.P,m.S,m.S,m.S]
    m.sdk.dc_messages.argtypes,m.sdk.dc_messages.restype=[m.P,m.S],m.P
    def history(db):
        p=m.sdk.dc_messages(db,b"long")
        try:return json.loads(C.string_at(p))
        finally:m.sdk.dc_free(p)
    with m.writer(root) as (_,db):
        assert m.sdk.dc_bind_identity(db,b"local")
        tiny=dict(before["models"][3],id="small",model="tiny",maxOutput=128,contextBudget=1024,contextReserve=128,deploymentLimit=1024)
        m.request(db,"config.save",revision=1,providers=before["providers"],models=before["models"]+[tiny])
        assert m.sdk.dc_transcript_restore(db,b"long",b"local",m.encode(dict(title="Long",messages=[dict(role="user",content="x"*4500),dict(role="assistant",content="OK")])))
        m.request(db,"chats.update",id="long",field="model",value="m0")
        history0=history(db)
        peer=m.request(db,"chats.metadata",id="chat")
    gui(root,"switch")
    with m.writer(root) as (_,db):
        assert history0==history(db) and peer==m.request(db,"chats.metadata",id="chat")
        assert m.request(db,"chats.metadata",id="long")["model"]=="m1"
    current=m.registry(root)
    route=current["providers"][-1]["routeID"]
    assert route.startswith("alias-imported-") and m.call(root,"model",route,"added")["profile"]["model"]=="added"
    assert m.call(root,"profile-default")["defaultProfileID"]=="m0"
    assert json.loads((root/"settings.json").read_bytes())["profileID"]=="m1"
    print("PASS E03 Swift 导入与切换后，包内默认项 m0，选中 m1，原历史与另一聊天未变")
def pricing():
    root=base/"money"
    # 价格种子只建合成账号绑定；没有任何登录材料。
    (base/"price.json").write_bytes(q.catalog("0.15"))
    original=q.seed(root)
    gui(root,"quote")
    price=m.call(root,"profile-pricing","saved")
    print("E06 CLI",price)
    assert price["available"] and not price["actualUsage"] and price["inputRate"]=="0.15"
    assert original==m.registry(root)
    view=m.call(root,"profile-advice","saved","topic",rev=2)
    print("E05 CLI",view)
    assert view["adviceAvailable"]
    (base/"expected.json").write_bytes(m.encode(view))
    gui(root,"advice","check-only")
    other=(base/"gui-fingerprint").read_text()
    if other!=view["advice"]["fingerprint"]:
        m.terminal(root,2,"profile-advice-apply","saved","topic",str(view["advice"]["selectedWindow"]),other,answer=b"yes\n",code=69)
        assert original==m.registry(root)
        print("PASS E05 CLI 拒绝异源指纹且未改配置")
    gui(root,"advice")
    saved=m.registry(root)
    assert saved["revision"]==3 and saved["models"][0]["contextAdviceReceipt"]["selectedWindow"]==view["advice"]["selectedWindow"]
    assert m.call(root,"profile-capabilities","saved")["profile"]["hasSavedAdvice"]
    print("PASS E05 Command 读到原生建议回执")
    with m.writer(root),closing(m.fixture_connect(root/"conversations.sqlite")) as db:
        raw,binding=db.execute("SELECT record,binding FROM configuration_reference_quotes WHERE model='saved'").fetchone()
        record=json.loads(raw)
        expired=int(time.time())-1
        for key,stamp in [("observedAt",expired-21600),("validUntil",expired)]:
            binding=binding.replace(str(record[key]),str(stamp))
            record[key]=stamp
        record["id"]=record["sourceHash"]=hashlib.sha256(binding.encode()).hexdigest()
        db.execute("UPDATE configuration_reference_quotes SET record=?, binding=? WHERE model='saved'",(json.dumps(record),binding))
        db.commit()
    gui(root,"expired")
    assert not m.call(root,"profile-pricing","saved")["available"]
    assert not m.call(root,"profile-advice","saved","topic",rev=3)["adviceAvailable"]
    print("PASS E06 过期报价双端不使用")
    gui(root,"stale")
    assert not m.call(root,"profile-pricing","saved")["available"]
def tools():
    root=base/"tools"
    m.seed(root)
    with m.writer(root) as (_,db):
        assert m.sdk.dc_bind_identity(db,b"local")
    view=m.call(root,"profile-advice","m0","chat",rev=1)
    print("E05 tools CLI",view)
    (base/"tools.json").write_bytes(m.encode(view))
    gui(root,"tools")
def legacy():
    root=base/"legacy"
    m.seed(root,"http://127.0.0.1:9/v1")
    with m.writer(root) as (cat,db):
        assert m.sdk.dc_bind_identity(db,b"local")
        rows=m.decode(m.sdk.dc_identity_request(cat,m.encode(dict(op="create",id="other",name="备用",kind="person",members=[]))))
        other=Path(next(row["directory"] for row in rows if row["id"]=="other"))
    files={"local":root/"settings.json","other":other/"settings.json"}
    for principal,mode,model in [("other","full-access",""),("local","agent","m0"),("other","request","")]:
        with m.writer(root) as (cat,db):
            epoch=next(row["epoch"] for row in rows if row["selected"])
            rows=m.decode(m.sdk.dc_identity_request(cat,m.encode(dict(op="select",id=principal,epoch=epoch))))
            assert next(row["id"] for row in rows if row["selected"])==principal
        f=files[principal]
        sibling=files["other" if principal=="local" else "local"]
        peer=lambda:sibling.read_bytes() if sibling.exists() else None
        saved=peer()
        raw=dict(general=dict(defaultPermissionMode=mode))
        if model: raw["profileID"]=model
        f.write_bytes(m.encode(raw))
        f.chmod(0o600)
        print("E03 input",principal,raw)
        gui(root,"legacy",f.parent,principal,mode,model)
        data=json.loads(f.read_bytes())
        assert data["general"]["defaultPermissionMode"]==mode and data["defaultProfileID"]==model
        assert f.stat().st_mode&0o777==0o600 and peer()==saved
        out=subprocess.check_output(m.command(root,["profile-default"],principal=principal),cwd=base,timeout=15)
        assert not any(key in out for key in m.private)
        read=json.loads(out)
        assert read["identity"]==principal and type(read["revision"]) is int
        print("PASS E03 0600 peer unchanged CLI",read)
        assert read.get("defaultProfileID","")==model
    for raw in (b"{}",b'{"profileID":2,"general":{"defaultPermissionMode":"agent"}}',b"{"):
        f.write_bytes(raw)
        gui(root,"legacy",f.parent,principal,"invalid","")
        assert f.read_bytes()==raw and peer()==saved
        print("PASS E03 invalid preserved",raw)
errors=[]
for check in [legacy,switching,pricing,tools]:
    try:check()
    except Exception:
        import traceback
        traceback.print_exc()
        errors.append(check.__name__)
assert not errors,errors
if failed:sys.exit("验收未通过 "+str(failed))
