"""将上轮的专属宿主切到固定的 mac3 和 SDK5，测试原件保持不变。"""
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import sys

here=Path(__file__).resolve().parent
root=here.parents[1]
lead=root/"reports/q23/lead"
base=root/"reports/q23/vault"
work=base/".work"
app=Path(os.environ["APP"])/"Contents"
debug=app/"MacOS/Dunlin Copilot.debug.dylib"
cli=Path(os.environ["CLI"])
sdk=Path(os.environ["SDK"])
assert __debug__ and sys.platform=="darwin"
assert work==Path(os.environ["VWORK"]).resolve() and work.is_dir()
assert Path(os.environ["HOME"]).resolve()==work/"home" and Path(os.environ["TMPDIR"]).resolve()==work/"tmp"
assert cli==app/"MacOS/dunlin" and sdk==root/"build/q23-e/libdunlin-test.dylib"
pins={
    "mac3-before.json":"ec52c9cbae64e463d02702b7eeb6b422e8608e7efd3401fc4503fb29f7b71a08",
    "mac3-after.json":"5e1c811c3660a6e3e7dec4e28ef21e390dd7339b4232032d4b0f9f88c6bef158",
    "mac3.ready":"715eb34d9d92acd093a3ad30dd0b94fc97d6a9b82bfdf5f9b7b32aaa865a8a91",
    "sdk5.ready":"d281df3679cc4c20591daa7922c3846ce728bb3aeddca1f6fa9f590f1978bcd3"}
clients=("artifact","bundle","panel_variants","offline_accounts","pipe_build")


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def verify():
    for path,key in pins.items():
        assert digest(lead/path)==key,path
        print("INPUT",key,path)
    for label,directory,count in [("mac3",app,4),("sdk5",root,1)]:
        pairs=re.findall(r"^([0-9a-f]{64})  (.+)$",(lead/(label+".ready")).read_text(),re.M)
        assert len(pairs)==count
        for expected,name in pairs:
            file=directory/name
            assert file.resolve().is_relative_to(directory.resolve()) and digest(file)==expected,file
            print("PASS",expected,file)
    before,after=(json.loads((lead/("mac3-"+tag+".json")).read_text()) for tag in ("before","after"))
    addition={"tests/q23-timeout/progress_audit.py":"33ed1ae9ac47a8ccea4029e0f7e596c69dc4d73657b9ee8011c38ec7846a9a0b"}
    assert len(before)==3185 and len(after)==3186 and not before.keys() & addition.keys()
    assert dict(before,**addition)==after
    print("PASS 3185 identical entries, only new test",addition)
    product={"dunlin-command/src/main.c","desktop/desktop.c","dunlin-command/src/desktop_workspace.inc",
             "dunlin-command/src/desktop_settings.inc","dunlin-command/src/desktop_features.inc",
             "desktop/mcp_tools.c","desktop/chat_cleanup_macos.h",
             "dunlin-copilot/macos/Sources/DunlinApp/Agent/GrantStore.swift"}
    count=0
    for line in (base/"pre-mac3/mac2-inputs.sha256").read_text().splitlines():
        key,name=line.split("  ",1)
        if name.startswith("tests/"):
            assert digest(root/name)==key,name
            count+=1
        elif not name.startswith("reports/"):
            product.add(name)
    print("PASS prior tests unchanged",count)
    for name in sorted(product):
        actual=digest(root/name)
        assert before[name]==actual,name
        print("SOURCE",actual,name)
    print("PASS product input count",len(product))


def client_source(label):
    assert label in clients
    source=(here/(label+".py")).read_text()
    # 只换校验器及目标名称，反向还原后必须逐字一致。
    updated=source.replace("verify_mac2","verify_mac3").replace('"mac2"','"mac3"').replace('"sdk3"','"sdk5"')
    assert updated.replace("verify_mac3","verify_mac2").replace('"mac3"','"mac2"').replace('"sdk5"','"sdk3"')==source
    return updated


if __name__=="__main__":
    dest=work/"mac3-clients"
    if len(sys.argv)==1:
        verify()
        dest.mkdir(exist_ok=True)
        for name in clients:
            file=dest/(name+".py")
            if not file.exists():
                with file.open("x") as f:
                    f.write(client_source(name))
            assert file.read_text()==client_source(name)
            print("CLIENT",digest(file),file.name)
    else:
        label=sys.argv.pop(1)
        assert label in clients
        for name in clients:
            assert (dest/(name+".py")).read_text()==client_source(name)
        sys.path[:0]=[str(dest),str(here)]
        runpy.run_path(str(dest/(label+".py")),run_name="__main__")
