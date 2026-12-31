"""真实待发区、仅文字切换与重开。只选择本轮创建的单像素图片，不发送聊天。"""
from pathlib import Path
import hashlib,json,os,pty,select,struct,subprocess,sys,zlib
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_models as m
base=Path(sys.argv[3])
root=base/"pics"
m.seed(root)
work=base/"pics-work"
def chunk(key,data):
    return struct.pack(">I",len(data))+key+data+struct.pack(">I",zlib.crc32(key+data))
img=work/"photo.dat"
img.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",1,1,8,6,0,0,0))+
                chunk(b"IDAT",zlib.compress(b"\0\x17\x2a\x63\xff"))+chunk(b"IEND",b""))
print("PNG",hashlib.sha256(img.read_bytes()).hexdigest())
def local(args,answer,rc,expected,during=None):
    a,b=pty.openpty()
    try:
        with subprocess.Popen(m.command(root,args),cwd=work,stdin=b,stderr=b,stdout=subprocess.PIPE) as proc:
            prompt=b""
            while b"[y/N]" not in prompt:
                ready=select.select([a,proc.stdout],[],[],12)[0]
                if a not in ready:break
                prompt+=os.read(a,4096)
            print("prompt",prompt)
            if answer:
                assert b"[y/N]" in prompt and b"model approval" not in prompt and all(x in prompt for x in expected)
                if during: during()
                os.write(a,answer)
            else:assert b"[y/N]" not in prompt
            out=proc.communicate(timeout=15)[0]
            print("rc",proc.returncode,out[:240])
            assert proc.returncode==rc
            return json.loads(out)
    finally:os.close(a);os.close(b)
with m.writer(root) as (_,db):
    assert m.sdk.dc_bind_identity(db,b"local")
    before=m.request(db,"chats.metadata",id="chat")
photo=local(["attachment-add","chat",str(img)],b"yes\n",0,[b"Identity local, chat chat"])
assert photo["items"][0]["format"]=="png"
def preview(db,target,mode):
    plan=m.request(db,"chats.model.preview",chat="chat",revision=1,target=target,imagePolicy=mode)
    print("pending",plan["pendingImageCount"],plan["pendingID"],photo["added"],photo["revision"])
    assert plan["pendingImageCount"]==1 and plan["pendingID"]==photo["revision"] and photo["items"][0]["id"]==photo["added"]
    print("plan",plan["currentID"],plan["currentImagePolicy"],plan["imagePolicy"],plan["canSwitch"],plan.get("reason"))
    return plan
with m.writer(root) as (_,db):
    plan=preview(db,"solo","images")
    assert not plan["canSwitch"] and plan["reason"]=="model_switch_image_capability_unconfirmed"
local(["--revision","1","switch-model","chat","solo"],None,1,[])
with m.writer(root) as (_,db):
    assert m.request(db,"chats.metadata",id="chat")==before
    plan=preview(db,"solo","textOnly")
    assert plan["canSwitch"]
    fields={k:plan[k] for k in ("currentID","historyHash","pendingID","currentImagePolicy","imagePolicy")}
    m.request(db,"chats.model.apply",chat="chat",target="solo",revision=1,**fields)
for answer,rc,target in [(b"n\n",1,"solo"),(b"yes\n",0,"m0")]:
    local(["--revision","1","switch-model","chat","m0"],answer,rc,[b"Switch next turn",b"Text only",b"Pending images are retained",b"input budget"])
    with m.writer(root) as (_,db):
        assert m.request(db,"chats.metadata",id="chat")==dict(before,model=target)
        assert preview(db,"solo" if target=="m0" else "m0","textOnly")["currentImagePolicy"]=="textOnly"
    out=subprocess.check_output(m.command(root,["attachment-list","chat"]),cwd=work,timeout=15)
    assert json.loads(out)["items"]==photo["items"]
print("PASS E03 image guard, pending image retained, textOnly preserved on decline and apply, original draft unchanged")
# 在已显示切换确认时追加待发内容，旧提示不得应用于新的待发队列。
later=work/"later.txt"
later.write_text("synthetic pending content")
updates=[]
def append_pending():
    updates.append(local(["attachment-add","chat",str(later)],b"yes\n",0,[b"Stage the selected local file later.txt"]))
local(["--revision","1","switch-model","chat","solo"],b"yes\n",1,
      [b"Text only",b"Pending images are retained",b"Target context window is unconfirmed"],append_pending)
assert len(updates)==1 and len(updates[0]["items"])==2 and updates[0]["revision"]!=photo["revision"]
assert updates[0]["items"][0]==photo["items"][0]
current=json.loads(subprocess.check_output(m.command(root,["attachment-list","chat"]),cwd=work,timeout=15))
assert current["items"]==updates[0]["items"] and current["revision"]==updates[0]["revision"]
with m.writer(root) as (_,db):
    assert m.request(db,"chats.metadata",id="chat")==before
    plan=m.request(db,"chats.model.preview",chat="chat",target="solo",revision=1,imagePolicy="textOnly")
    assert plan["pendingID"]==current["revision"] and plan["currentImagePolicy"]=="textOnly"
print("PASS E03 unconfirmed target window, stale confirmation rejected, both pending items and draft preserved")
