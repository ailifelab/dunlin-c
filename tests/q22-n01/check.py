"""真实身份库与回环目录。用量由链接夹具验证目标和槽位。"""
import ctypes as C
import os, sys, threading
from pathlib import Path
from http.server import HTTPServer
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from cli_desktop_discovery import Inventory
from cli_desktop_controls import data, encode, invoke, sdk

base=Path(os.environ["HOME"])
root=base/"profiles"
root.mkdir()
os.environ["DUNLIN_TEST_VAULT_ROOT"]=str(base)
slots=base/"slots"
slots.mkdir()
ref="ck"+"a"*32
(slots/ref).write_text("0")
sdk.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p]
class CheckedInventory(Inventory):
    def do_GET(self):
        expected="Bearer synthetic-private-2" if self.path=="/v1/private/models" else None
        assert self.headers.get("Authorization")==expected
        super().do_GET()

private="ck"+"c"*32
(slots/private).write_text("1")
with HTTPServer(("127.0.0.1",0),CheckedInventory) as peer:
    peer.calls=[]
    peer.reply=(200,None)
    threading.Thread(target=peer.serve_forever,daemon=True).start()
    url=f"http://127.0.0.1:{peer.server_port}/v1"
    provider=dict(id="solo",name="provider",protocolName="chat",endpoint=url+"/provider",authentication="none")
    solo=dict(id="solo",name="solo",protocolName="chat",endpoint=url,authentication="none",model="wire",maxOutput=256,providerID="")
    paid=dict(solo,id="paid",authentication="bearer",credentialID=ref,credentialRevision=1,endpoint="https://api.moonshot.cn/v1")
    models=[solo,paid,dict(paid,id="private",endpoint=url+"/private",credentialID=private),
            dict(solo,id="env",authentication="auto",keyEnvironment="PRIVATE_KEY_NAME"),
            dict(solo,id="mixed",credentialID=private+"d"),
            dict(solo,id="linked",providerID="solo",endpoint=provider["endpoint"]),
            dict(solo,id="broken",authentication="auto",credentialID="missing"),
            dict(solo,id="absent",authentication="bearer",credentialRevision=1,credentialID="ck"+"b"*32),
            dict(solo,id="collision",authentication="bearer",credentialRevision=1,credentialID="solo")]
    catalog=sdk.dc_identity_open(bytes(root))
    store=sdk.dc_open(bytes(root))
    assert catalog and store and sdk.dc_bind_identity(store,b"local")
    def request(op,**kwargs):
        return data(sdk.dc_workspace_request(store,encode(dict(op=op,**kwargs))))
    request("config.save",revision=0,providers=[provider],models=models)
    before=request("config.list")
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    def run(cmd,arg,code=0,revision="1",identity="local"):
        result=invoke(root,"--identity",identity,"--revision",revision,cmd,arg,code=code)
        assert "synthetic-private" not in str(result) and ref not in str(result)
        print("PASS",cmd,arg,code,revision,identity,flush=True)
        return result
    for cmd in ("discover","provider-usage"):
        run(cmd,"model:",64)
        run(cmd,"model:solo",69,"0")
        run(cmd,"model:solo",69,identity="other")
        for name in ("linked","broken","collision","missing","env","mixed"):
            run(cmd,"model:"+name,69 if cmd=="discover" else 1)
    run("discover","model:absent",69)
    run("provider-usage","model:solo",1)
    run("provider-test","model:solo",64)
    run("provider-check","model:solo",64)
    assert not peer.calls
    result=run("discover","model:solo")
    assert result["modelID"]=="solo" and "providerID" not in result and [m["id"] for m in result["models"]]==["a","b"]
    assert peer.calls==[("/v1/models",False),("/v1/models?after=a",False)]
    peer.reply=(200,dict(data=[dict(id="provider-only")]))
    assert run("discover","solo")["providerID"]=="solo" and peer.calls[-1]==("/v1/provider/models",False)
    result=run("provider-usage","model:paid")
    assert result["modelID"]=="paid" and result["usage"]==dict(remaining=37)
    (slots/ref).unlink()
    run("provider-usage","model:paid",1)
    assert run("discover","model:private")["modelID"]=="private"
    assert len(peer.calls)==4 and peer.calls[-1]==("/v1/private/models",True)
    (slots/private).unlink()
    run("discover","model:private",69)
    assert len(peer.calls)==4
    store=sdk.dc_open(bytes(root))
    assert request("config.list")==before
    sdk.dc_close(store)
    print("PASS config unchanged",peer.calls)
    peer.shutdown()
