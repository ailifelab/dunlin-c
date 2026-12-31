"""真实签名、独立身份库和未启用的静态包。仅通过标准输入交给命令。"""
import ctypes as C
import json, os, subprocess, sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from cli_desktop_controls import cli, data, sdk
from desktop_catalog_bundle_fixture import create_archive, create_artifact, encode, sha, signed, signer

root=Path(os.environ["HOME"])/"profiles"
root.mkdir(mode=0o700)
sdk.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p]
sdk.dc_catalog_call.argtypes=[C.c_void_p,C.c_char_p,C.c_void_p]
sdk.dc_catalog_call.restype=C.c_void_p
catalog=sdk.dc_identity_open(bytes(root))
db=sdk.dc_open(bytes(root))
assert catalog and db and sdk.dc_bind_identity(db,b"local")
url="https://example.invalid"
data(sdk.dc_catalog_call(db,encode(dict(op="catalog.add",id="owned",title="PRIVATE_source",
                                       url=url+"/catalog",publicKey=signer.public)),None))
sdk.dc_close(db)
sdk.dc_identity_close(catalog)
M=1<<20

def run(spec,body=b"",code=0,program=cli):
    args=[program,"--json","--desktop-data",str(root),"--identity","local"]
    if body: args.append("--stdin")
    p=subprocess.run(args+spec.split(),input=body,capture_output=True,timeout=40,cwd=root.parent)
    print(Path(program).name,spec.split()[0],len(body),sha(body),p.returncode,flush=True)
    assert p.returncode==code and not p.stderr,(spec,p.stderr[:200],p.stdout[:300])
    assert b"PRIVATE_" not in p.stdout and b"example.invalid" not in p.stdout
    result=json.loads(p.stdout)
    assert result.get("status")=="error" if code else result.get("identity")=="local"
    return result

def verify(body,code=0,digest=None):
    return run(f"plugin-source-verify owned {digest or sha(body)} confirm-verify",body,code)

rows=[]
for i in range(310):
    variants=[create_artifact(url,"owned-"+str(i),version="1.0."+str(v))[0] for v in range(6)]
    rows.append(dict(variants[0],versions=[item["versions"][0] for item in variants]))
small=signed(1,rows[:1]).encode()
big=signed(2,rows).encode()
assert len(small)<M<len(big)<4*M
assert verify(small)["sources"][0]["revision"]==1
if len(sys.argv)>3:
    run(f"plugin-source-verify owned {sha(big)} confirm-verify",big,64,sys.argv[3])
verify(big,64,"0"*64)
verify(encode(dict(json.loads(big),signature="00"*64)),1)
verify(big.ljust(4*M+1),64)
verify(big+b"\x00",64)
verify(big+b"\xff",64)
assert run("plugin-catalog")["sources"][0]["revision"]==1
assert verify(big)["sources"][0]["revision"]==2
source=run("skill-catalog")["sources"][0]
assert len(source["entries"])==310 and sum(len(x["versions"]) for x in source["entries"])==1860
print("PASS 310 packages 1860 versions")
theme=dict(protocol="dunlin.extension",major=1,packageId="owned-theme",version="1.0.0",kind="theme",
    displayName="PRIVATE_TITLE",engines=dict(dunlin="desktop@1",host="native-theme"),platforms=["macos"],
    architectures=["arm64"],capabilities=[],requires=[],dependencies=[],theme=dict(scheme="dark",tokens=dict(accent="#7755ff")))
skill=json.loads(create_artifact(url,"owned-book")[1])["manifest"]
entries=[]
packages=[]
for kind,manifest,files in [
    ("plugin",theme,{"dunlin.json":encode(theme)}),
    ("skill",skill,{"SKILL.md":b"---\nname: owned-book\nversion: 1.0.0\n---\nOffline.\n"})]:
    files["notes.txt"]=b"x"*800000
    entry,raw=create_archive(url,manifest,files)
    assert len(raw)>M
    raw=raw.ljust(12*M)
    entry["versions"][0]["digest"]=sha(raw)
    entries.append(entry)
    packages.append((kind,manifest["packageId"],raw))
envelope=signed(3,entries).encode().ljust(4*M)
assert verify(envelope)["sources"][0]["revision"]==3
for kind,name,raw in packages:
    cmd=f"{kind}-install-file owned {name} 1.0.0"
    def install(body,code=0,digest=None,confirm="confirm-install"):
        return run(f"{cmd} {digest or sha(body)} {confirm}",body,code)
    if len(sys.argv)>3:
        run(f"{cmd} {sha(raw)} confirm-install",raw,64,sys.argv[3])
    install(raw+b" ",64)
    install(raw,64,confirm="confirm-other")
    install(raw,64 if kind=="plugin" else 69,"0"*64)
    install(raw[:-1],1 if kind=="plugin" else 69)
    assert not run(kind+"-list")[kind+"s"]
    receipt=install(raw)
    assert not receipt[kind]["enabled"]
    print("PASS",kind,"signed offline install disabled")
index=b"{}".ljust(M+1)
run(f"plugin-community-import owned {sha(index)} confirm-index",index,64)
private=b"{}".ljust(32769)
run(f"plugin-config-save catalog:owned owned-theme 1.0.0 {'0'*64} {sha(private)} confirm-replace",private,64)
print("PASS unchanged community and config caps")
