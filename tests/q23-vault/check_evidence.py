"""按原始路径和校验值核验新旧证据。临时宿主删除后仍能核对两版报告。"""
import hashlib
import json
from pathlib import Path
import re
import sys

root=Path(__file__).resolve().parents[2]
base=root/"reports/q23/vault"
before=base/"pre-mac2"
assert __debug__ and sys.platform=="darwin"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_index(path,old=False):
    rows=path.read_text().splitlines()
    assert rows
    for line in rows:
        checksum,name=line.split("  ",1)
        item=root/name
        assert item.resolve().is_relative_to(root)
        if old and item.parent==base and item.name in ("BLOCKER.md","REPORT.md","rows.json"):
            item=before/item.name
        assert digest(item)==checksum,name
    print("PASS",len(rows),path.relative_to(root))


def read(stem):
    return (base/(stem+".log")).read_text()


def main():
    for name in ("evidence.sha256","inputs.sha256"):
        assert digest(base/name)==digest(before/name)
    check_index(before/"evidence.sha256",True)
    tests=[s.split("  ",1) for s in (before/"inputs.sha256").read_text().splitlines() if "  tests/q23-vault/" in s]
    assert tests and all(digest(root/p)==h for h,p in tests)
    print("PASS old vault test inputs",len(tests))
    assert read("mac2/ready-after")==read("mac2/ready-2")
    assert read("mac2/ready-after").count(" pinned\n")==31
    print("PASS identical ready fingerprints at start and finish")
    failed=[]
    for folder in ["fix","mac2"]:
        for status in (base/folder).glob("*.exit"):
            code=status.read_text().strip()
            log=status.with_suffix(".log").read_bytes()
            assert log and not any(secret in log for secret in (b"memory-old-",b"memory-refresh-",b"memory-renewed",
                b"fixture-private-",b"synthetic-private-",b"ofm-aaaa",b"plan-kimi-",b"private-memory-error",
                b"access_token",b"refresh_token"))
            if code!="exit=0":
                assert code=="exit=1"
                failed.append(str(status.relative_to(base)))
            else:
                assert b"FAIL " not in log and b"Traceback (" not in log
    assert sorted(failed)==["fix/logic-1.exit","mac2/ready-1.exit"]
    assert "UnicodeDecodeError" in read("fix/logic-1") and "AssertionError" in read("mac2/ready-1")
    print("PASS preserved two harness failures, no synthetic secrets in raw logs")
    old=read("renew-repro-2")
    assert all("RUN "+mode+" exit 1" in old for mode in ["unsaved","rotated"])
    expected=("current expired unsaved rotated network rejected write unlock switch stale extra-register "
              "extra-rebind extra-stale extra-foreign extra-revoke extra-remove extra-change extra-token extra-invalid").split()
    for stem in ["fix/all-1","mac2/artifact-1","mac2/sdk3-1"]:
        output=read(stem)
        matches=re.findall(r"^RUN ([a-z-]+) exit 0 binary ([a-f0-9]{64})$",output,re.M)
        assert [s for s,_ in matches]==expected and len({h for _,h in matches})==1
        assert output.count("PASS malformed renewal rejected before vault")==8
        for mode in ("unsaved","rotated"):
            assert re.search("^"+mode+" reads [0-9]+ refresh 1 save attempts 1 saved 1 ",output,re.M)
        print("PASS",stem,len(matches),matches[0][1])
    for stem,count in [("fix/panel-1",1),("mac2/panel-1",1),("mac2/sdk3-panel-1",1),("mac2/panel-variants-1",4)]:
        output=read(stem)
        assert output.count("private NSButton.performClick")==count*2
        assert output.count("PASS failed click preserves retry")==output.count("PASS second click restores")==count
    print("PASS 6 directly linked panel cases plus 1 locally recompiled case")
    assert read("mac2/ledger-1").count("identity_lock")==12
    assert read("mac2/usage-1").count("usage callbacks 12 model requests 0")==4
    assert read("mac2/usage-1").count("usage callbacks 0 model requests 0")==1
    assert read("mac2/cross-1").count("PASS bundle account-status")==6
    assert "PASS terminal only Kimi and DeepSeek" in read("mac2/terminal-1")
    for stem in ("mac2/bundle-1","mac2/bundle-sdk3-1"):
        assert read(stem).count("PASS post-renewal CLI")==5
        assert read(stem).count("PASS bundle rejects non-terminal")==8
    print("PASS lock, usage, cross-client, lifecycle, CLI reopens and rejection counts")
    rows=json.loads((base/"rows.json").read_text())
    assert [r["id"] for r in rows]==["E07","E08","E09","E10"]
    for row in rows:
        assert set(row)=={"id","cli","gui","status","evidence","limits"} and all(row.values())
        assert row["status"]=="unverified"
        for name in row["evidence"]:
            p=root/name
            assert p.resolve().is_relative_to(base) and p.is_file() and p.stat().st_size
    print("PASS rows and all evidence targets")
    if "--private" in sys.argv:
        check_index(base/"mac2/hosts.sha256")
    if "--sealed" in sys.argv:
        check_index(base/"mac2-evidence.sha256")
    if "--source" in sys.argv:
        check_index(base/"mac2-inputs.sha256")


if __name__=="__main__":
    main()
