"""只用主线程提供的受信上游包，回环播放原有元数据和压缩字节。"""
import base64
from hashlib import sha512
import io
import json
import os
from pathlib import Path
import sys
import tarfile
from urllib.parse import urlsplit

sys.path.insert(0,str(Path(__file__).resolve().parent))
import mac2
mac2.check()
sys.argv=[__file__,str(mac2.cmd),str(mac2.debug)]
import exercise as e

e.exe=mac2.q/"publisher-debug"
p,wb=e.p,e.wb
name,tag="dsh-catppuccin","0.2.6"
repo="https://github.com/zhijun-dai/Catppuccin-dsh-theme"
root_assets=mac2.repo/".tmp/q23-lead/theme"
tg=root_assets/(name+"-"+tag+".tgz")
metadata=root_assets/"package.json"
pin="85391d4838a8d861699fe5c55078d74d0f9feaafc6332c905ee9fb3cb368442b"


def install(root):
    blob=tg.read_bytes()
    raw=metadata.read_bytes()
    info=json.loads(raw)
    assert e.sha(blob)=="118d25987068d6120eb3b095364f7bdd2b48e4a1775de9c35115f16fbfa12060"
    assert info["name"]==name and info["version"]==tag
    assert info["repository"]["url"]=="git+"+repo+".git"
    assert info["dist"]["tarball"]=="https://registry.npmjs.org/"+name+"/-/"+tg.name
    assert info["dist"]["integrity"]=="sha512-"+base64.b64encode(sha512(blob).digest()).decode()
    with tarfile.open(fileobj=io.BytesIO(blob),mode="r:gz") as archive:
        assert len(archive.getmembers())==18
        assert all(item.isfile() and item.name.startswith("package/") and ".." not in Path(item.name).parts
                   for item in archive.getmembers())
        assert e.sha(archive.extractfile("package/lib/client.js").read())==pin
    print("UPSTREAM",name,tag,"metadata",e.sha(raw),"tgz",e.sha(blob),info["dist"]["integrity"],"client",pin)
    body=e.encode(dict(format=1,plugins=[dict(name=name,repository=dict(url=repo))]))
    p.confirm(root,"plugin-community-add","fixed","Offline","https://example.invalid/index")
    p.run(root,"--stdin","plugin-community-import","fixed",e.sha(body),"confirm-index",body=body)
    version="/"+name+"/"+tag
    binary=urlsplit(info["dist"]["tarball"]).path
    with p.private_catalog(root,registry=True) as (_,served,paths):
        assert os.environ["https_proxy"].startswith("http://127.0.0.1:")
        # 列表只列此版本。单版本元数据与包内容逐字节来自主线程只读件。
        served["/"+name]=e.encode({"name":name,"repository":info["repository"],"dist-tags":{"latest":tag},"versions":{tag:info}})
        served[version]=raw
        served[binary]=blob
        _,engine,installed=e.gui(root,e.step("assets"),e.step("engine",method="enable",path=str(e.node)),
                       e.step("community",method="install",source="fixed",package=name,version=tag))
        print("INSTALL",engine["healthy"],installed["message"],paths)
        assert paths==["/"+name,version,binary] and "默认停用" in installed["message"]
    row,=e.listed(root)
    ref=p.bound(row)
    assert ref[:3]==("npm:"+name,name,tag+"+dunlin.3") and not row["enabled"]
    print("PASS 包未改动，目录导入、正式 catalog.npm.install 后默认停用",ref)
    return ref


def read_snapshot(root):
    item,=e.dsh(root,e.step("theme-read"))
    assert item["ok"]
    style,=json.loads(item["value"])
    assert len(style["preferences"])==4 and style["owner"]
    print("GUI active",style["owner"],style["glow"],style["glass"],style["preferences"])
    return style


def exercise_theme(root):
    ref=install(root)
    def view():
        return p.run(root,"plugin-presentation",*ref)["presentation"]
    assert p.confirm(root,"plugin-enable",*ref,*wb.host)["activationVerified"]
    assert view()=={"published":False}
    page,current=e.dsh(root,e.step("theme-web"),e.step("theme-read"))
    print("PAGE",page)
    assert page["publisher"] and page["writes"]>=1 and not page["errors"]
    assert "extensions.presentation.write=ok" in page["trace"]
    original,=json.loads(current["value"])
    first=view()
    print("CLI first",first)
    assert first["published"] and first["glow"]==original["glow"] and first["glass"]==original["glass"]
    for key in ("selected","global"):
        assert first[key+"Bytes"]==len(original[key+"CSS"].encode())>0
        assert key+"CSS" not in first
    assert read_snapshot(root)==original
    print("PASS 正式受信页面真实写入，Swift 活动读回，CLI 投影与重新激活后读取一致")
    def edit(previous,value,choices=("load","run"),code=0):
        wb.invoke(root,ref,"plugin-presentation-set",previous,body=value,choices=choices,code=code)
    patch=dict(glow=not first["glow"],glass={"blur":40,"frost":100,"brightness":0,"mode":"compat"})
    edit(first["hash"],patch,("load","no"),1)
    assert view()==first
    edit(first["hash"],patch)
    later=view()
    assert later["hash"]!=first["hash"] and later["glow"]==patch["glow"]
    assert later["glass"]==dict(first["glass"],**patch["glass"])
    for key in ("globalBytes","selectedBytes"):
        assert first[key]==later[key]
    live=read_snapshot(root)
    assert live==dict(original,glass=later["glass"],glow=later["glow"])
    print("PASS 取消未修改，CLI 手工操作后两端读回，CSS 原样保留",later)
    edit(first["hash"],{"glow":first["glow"]},(),1)
    edit(later["hash"],patch,("load","run"),1)
    assert view()==later
    with wb.loaded(root,ref) as (db,owner):
        clean={k:v for k,v in live.items() if k not in ("owner","preferences")}
        for expected,who,value,error in [
            (later["hash"],dict(owner,instance="stale"),clean,"stale_presentation_owner"),
            (first["hash"],owner,clean,"presentation_update_unconfirmed"),
            (later["hash"],owner,dict(clean,selectedCSS=".q23{}"),"presentation_update_unconfirmed"),
            (later["hash"],owner,dict(clean,globalCSS=".q23{}"),"presentation_update_unconfirmed"),
            (later["hash"],owner,dict(clean,glass=dict(clean["glass"],blur=41)),"invalid_theme_presentation")]:
            bad=p.extension(db,"extensions.presentation.write",**who,value=value,expectedHash=expected)
            print("EXPECTED",error,bad.get("error"))
            assert not bad["ok"] and bad["error"]==error
        assert p.call(db,"extensions.presentation.read")==[live]
    assert view()==later
    print("PASS 旧实例、旧摘要、无变动、两类 CSS 变更和越界参数均不产生写入")
    assert not p.confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    off,read=e.gui(root,e.step("list"),e.step("theme-read"))
    assert not off["items"][0]["enabled"] and not off["items"][0]["active"]
    assert read["ok"] and json.loads(read["value"])==[]
    # 页面只投影已启用的客户端。停用后命令须拒绝，活动展示集合须为空。
    denied=p.run(root,"plugin-presentation",*ref,code=1)
    print("DISABLED CLI",denied)
    assert denied["text"].startswith("页面未启用") and "presentation" not in denied
    edit(later["hash"],{"glow":first["glow"]},(),1)
    assert read_snapshot(root)==live
    assert not p.confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    assert json.loads(e.one(root,"theme-read")["value"])==[]
    print("PASS 停用后不再投影，拒绝停用写入，显式激活读回此前值，再次停用仍回退")


with e.identity() as root:
    print("HOST",mac2.digest(e.exe))
    exercise_theme(root)
