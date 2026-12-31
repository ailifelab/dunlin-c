"""验证 E07–E10 的当前结果、旧证据映射和原始二进制来源。只读，无需运行主应用。"""
import hashlib
import json
from pathlib import Path
import re
import sys

root=Path(__file__).resolve().parents[2]
base=root/"reports/q23/vault"
run=base/"mac3"
old=base/"pre-mac3"
assert __debug__ and sys.platform=="darwin"


def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def verify_index(index,backup=None):
    items=index.read_text().splitlines()
    assert items
    for item in items:
        key,name=item.split("  ",1)
        p=root/name
        assert p.resolve().is_relative_to(root)
        if backup and p.parent==base and (backup/p.name).is_file():
            p=backup/p.name
        assert digest(p)==key,name
    print("PASS",len(items),index.relative_to(root))
    return len(items)


def get(name):
    return (run/(name+".log")).read_text()


def check():
    assert verify_index(base/"evidence.sha256",base/"pre-mac2")==90
    for item in ("mac2-inputs.sha256","mac2-evidence.sha256"):
        assert digest(base/item)==digest(old/item)
    assert verify_index(base/"mac2-evidence.sha256",old)==161
    previous=(base/"renew-repro-2.log").read_text()
    assert all(("RUN "+label+" exit 1") in previous for label in ("unsaved","rotated"))
    stages=re.findall(r"^vault_case ([a-z-]+) ",(root/"tests/q23-vault/replay_mac3.zsh").read_text(),re.M)
    assert len(stages)==len(set(stages))==21
    for stage in stages:
        assert (run/(stage+".exit")).read_text()=="exit=0\n",stage
        output=get(stage)
        assert output and "Traceback (" not in output and "FAIL " not in output,stage
        assert not any(s in output for s in ("memory-old-","memory-refresh-","memory-renewed","fixture-private-",
            "synthetic-private-","ofm-aaaa","plan-kimi-","private-memory-error","access_token","refresh_token")),stage
    print("PASS 21 staged checks, no private markers in logs")
    assert get("ready")==get("after")
    assert "PASS product input count 40" in get("ready") and "PASS prior tests unchanged 45" in get("ready")
    assert get("loaded").count("loaded pinned Mach-O")==2
    for key,tag in (("app","mac3"),("sdk","sdk5")):
        assert "PASS direct dynamic imports "+tag in get(key)
        assert "PASS direct dynamic imports "+tag in get(key+"-panel")
        assert "PASS direct dynamic imports "+tag in get("other-panels")
        assert "PASS "+tag+" loaded pinned Mach-O" in get("loaded")
    print("PASS entry fingerprints, product inputs, dynamic imports, UUIDs and loaded paths")
    expected=("current expired unsaved rotated network rejected write unlock switch stale extra-register "
              "extra-rebind extra-stale extra-foreign extra-revoke extra-remove extra-change extra-token extra-invalid").split()
    for stage in ("local","app","sdk"):
        output=get(stage)
        runs=re.findall(r"^RUN ([a-z-]+) exit 0 binary ([a-f0-9]{64})$",output,re.M)
        assert [s for s,_ in runs]==expected and len({v for _,v in runs})==1
        for label in ("unsaved","rotated","expired"):
            assert re.search("^"+label+" reads [0-9]+ refresh 1 save attempts 1 saved 1 ",output,re.M)
        assert output.count("PASS malformed renewal rejected before vault")==8
        assert output.count("PASS concurrent renewal refused by account lock")==3
        assert output.count("PASS no model or connection test")==9
        assert output.count("PASS explicit production panel save")==2
        print("PASS",stage,len(runs),runs[0][1])
    for stage,total in (("panel",1),("app-panel",1),("sdk-panel",1),("other-panels",4)):
        output=get(stage)
        assert output.count("private NSButton.performClick")==2*total
        assert output.count("PASS failed click preserves retry")==output.count("PASS second click restores")==total
        assert output.count("PASS renew control gone")==total
    for name in ("mac3","sdk5"):
        for attempt in ("unsaved","rotated"):
            assert "PANEL "+name+" "+attempt in get("other-panels")
    print("PASS six dynamic panel cases and one local panel, 14 private button clicks")
    for stage in ("app-bundle","sdk-bundle"):
        output=get(stage)
        assert output.count("PASS bundle rejects non-terminal")==8
        assert output.count("PASS bundle rejects missing and stale")==3
        assert output.count("PASS post-renewal CLI")==5
        assert "PASS OFM settings" in output
    assert get("ledger").count("identity_lock")==12
    assert get("usage").count("usage callbacks 12 model requests 0")==4
    assert get("usage").count("usage callbacks 0 model requests 0")==1
    assert "PASS independent model-key preserves provider" in get("keys")
    assert "PASS Swift editor import persisted" in get("keys")
    assert get("pipe").count("PASS no callback socket or real HTTP imports")==3
    assert "PASS terminal only Kimi and DeepSeek" in get("terminal")
    assert "PASS cross only Kimi and DeepSeek" in get("cross")
    assert get("cross").count("PASS bundle account-status")==6
    for code in (401,403,429,503):
        assert get("cross").count("PASS catalog HTTP "+str(code))==2
    print("PASS two-way settings, identities, CLI, usage, cancellation and catalog evidence")
    rows=json.loads((base/"rows.json").read_text())
    assert [r["id"] for r in rows]==["E07","E08","E09","E10"]
    for row in rows:
        assert set(row)=={"id","cli","gui","status","evidence","limits"} and all(row.values())
        assert row["status"]=="unverified" and "mac3" in row["cli"]
        for name in row["evidence"]:
            p=root/name
            assert p.resolve().is_relative_to(base) and p.is_file() and p.stat().st_size
    for page in [base/"REPORT.md",base/"FIX_READY.md",run/"RUN.md"]:
        for name in re.findall(r"\]\(([^)]+)\)",page.read_text()):
            assert (page.parent/name).resolve().is_file(),name
    print("PASS four rows, evidence targets, Markdown links")
    if "--private" in sys.argv:
        verify_index(run/"hosts.sha256")
    if "--source" in sys.argv:
        verify_index(base/"mac3-inputs.sha256")
    if "--sealed" in sys.argv:
        verify_index(base/"mac3-evidence.sha256")


if __name__=="__main__":
    check()
