"""独立检查 mac3 日志、候选一致性、历史清单和本轮逐行证据。"""
from hashlib import sha256
from pathlib import Path
from io import BytesIO
import ast
import json
import re
import tarfile

base=Path("reports/q23/workbench")
folder=base/"mac3"


def read(key):
    return (folder/key).read_text()


def assert_archive(tar,manifest):
    checked=0
    for line in tar.extractfile(str(manifest)).read().decode().splitlines():
        expected,path=line.split("  ",1)
        assert sha256(tar.extractfile(path).read()).hexdigest()==expected,path
        checked+=1
    print("PASS original",manifest,checked)


with tarfile.open(folder/"before-mac3.tar.gz") as old:
    assert_archive(old,base/"mac2/SHA256SUMS")
    for item in old.getmembers():
        path=Path(item.name)
        if path not in (base/"REPORT.md",base/"rows.json"):
            assert old.extractfile(item).read()==path.read_bytes(),path
    with tarfile.open(fileobj=BytesIO(old.extractfile(str(base/"mac2/before-mac2.tar.gz")).read())) as older:
        assert_archive(older,base/"SHA256SUMS")
    print("PASS immutable pre-mac3 files",len(old.getmembers()))

pins={}
for name in ["mac3.ready","sdk5.ready"]:
    pins.update((k,d) for d,k in re.findall("^([a-f0-9]{64})  (.*)$",read(name),re.M))
assert len(pins)==5
cli=pins["MacOS/dunlin"]
sdk=pins["build/q23-e/libdunlin-test.dylib"]
debug=pins["MacOS/Dunlin Copilot.debug.dylib"]
assert all(v in read("pin.log") and v in read("end-pin.log") for v in pins.values())
assert read("end-pin.log").count("SOURCE ")==21
assert "PASS target-specific Swift host linkage" in read("links.log")
print("PASS pinned mac3 and sdk5, 21 identical source inputs")
raw=read("baseline.log")
for token in [cli,sdk,"DONE 12","PASS 12 plugin action groups","PASS 12 plugin CLI groups",
              "PASS plugin signed offline install disabled","PASS unchanged community and config caps",
              "PASS default, pipe, invalid arguments, unchanged store","PASS no installation"]:
    assert token in raw,token
print("PASS baseline 3 x 12, signed offline package, terminal and source scenarios")

groups={"h03":"policy faults recover","h04":"commands","h05-web":"web",
        "h01-h02":"inventory lifecycle grants button","h07":"catalog downloads",
        "h08":"community versions","h06":"hostcontrols engine",
        "h06-h07":"asset_bundle","h05":"page storage jobs"}
cases=[]
sdk_log=read("sdk.log")
for label,steps in groups.items():
    log=read(label+".log")
    names=steps.split()
    assert log.strip().endswith("PASS groups "+str(len(names)))
    assert re.findall("^DONE (.*)$",log,re.M)==names
    assert all(t in log for t in (cli,debug,"visible=0"))
    cases.extend(names)
assert len(cases)==19 and len(set(cases))==19
assert re.findall("^DONE (.*)$",sdk_log,re.M)==cases
assert sum(map(int,re.findall("^PASS groups ([0-9]+)$",sdk_log,re.M)))==len(cases)
for key in [cli,sdk]:
    assert sdk_log.count("SHA256 "+key+" ")==len(groups)
assert not re.findall("^END .* [1-9][0-9]* 20",read("sequence.log"),re.M)
assert len(re.findall("^END .* 0 20",read("sequence.log"),re.M))==14
for log in folder.glob("*.log"):
    contents=log.read_text()
    assert "Traceback (most recent call last)" not in contents and "visible=1" not in contents,log
print("PASS 19 distinct scenarios twice via debug and sdk5, no visible window",cases)

for token in ["STATUS ready","STATUS host_required","STATUS unavailable","单次恢复","零写入",cli,sdk]:
    assert token in read("rollback.log"),token
for token in ["extension_recovery_trial_unavailable","C 原因 client client_surface_failed","PASS 签名包隔离试启动通过",
              "PASS 复查后配置变化拒绝激活","审查消耗一次"]:
    assert token in read("node.log"),token
assert "未隔离原生主题" in read("native.log")
for key in ["sdk.log","h03.log"]:
    assert "trusted_python_recovery_environment_unavailable" in read(key)
print("PASS H03 signed guest recovery, stale configuration denial, manual activation and trusted Python rejection")

for key in ["theme.log","projection.log","projection-repeat.log"]:
    log=read(key)
    for token in ["catalog.npm.install=ok","extensions.presentation.write=ok","5997","10105",
                  "旧实例、旧摘要","DISABLED CLI","再次停用仍回退","118d25987068d6120eb3b095364f7bdd2b48e4a1775de9c35115f16fbfa12060",
                  "85391d4838a8d861699fe5c55078d74d0f9feaafc6332c905ee9fb3cb368442b"]:
        assert token in log,(key,token)
for k in ["global","selected"]:
    values=[]
    for key in ("projection.log","projection-repeat.log"):
        matches=re.findall("^CSS "+k+r" (\d+) ([0-9a-f]{64})$",read(key),re.M)
        assert len(matches)>=2
        values+=matches
    assert len(set(values))==1,(k,values)
    print("PASS H05 identical CSS",k,values[0])
for key in ("h05-web.log","sdk.log"):
    assert "pressed-on-page click true" in read(key) and "saved-in-command click false" in read(key)
print("PASS H05 genuine WebKit theme publisher and cancellation, stale write and disabled fallback")
rows=json.loads((base/"rows.json").read_bytes())
assert [r["id"] for r in rows]==["H%02d"%i for i in range(1,9)]
for r in rows:
    assert set(r)==set("id cli gui status evidence limits".split()) and all(r.values())
    assert r["status"]=="pass"
    for key in r["evidence"]:
        p=Path(key)
        assert p.is_relative_to(folder) and p.is_file() and not p.is_symlink() and p.stat().st_size
    assert str(folder/"sdk.log") in r["evidence"]
    print("PASS references",r["id"],len(r["evidence"]))
for p in Path("tests/q23-workbench").glob("*.py"):
    ast.parse(p.read_bytes())
print("PASS mac3 audit")
