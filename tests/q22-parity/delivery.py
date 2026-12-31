"""核对交付依赖、文内引用和现场候选清单。只读，不执行归档文件或应用。"""
from pathlib import Path
import re
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
from base import (HERE, OLD, OUT, ROOT, check, dependencies, read, relative, sha)
from tree import INITIAL, load
from verify import ARCHIVE_REF, SIGNATURES


SUMS=OUT/"SHA256SUMS"


def required():
    files={INITIAL,SIGNATURES,ARCHIVE_REF,OLD/"artifacts.py",OLD/"evidence.py",
           HERE.parent/"fixture_ed25519.py",HERE.parent/"desktop_catalog_bundle_fixture.py"}
    files.update(ARCHIVE_REF.parent/t["log"] for t in read(ARCHIVE_REF)["tests"])
    files.update(dependencies())
    files.update(p for p in HERE.iterdir() if p.is_file() and p.suffix in (".txt",".psv",".py"))
    # 新批号的报告可以并存，不将它们反向纳入已封存的清单。
    files.update(OUT/name for name in ("REPORT.md","MATRIX.md","COMMANDS.md","SWIFT.md","RECEIPTS.md",
                  "NOW.md","NEW.md","ACCEPTANCE.md","handoff.md","handoff.json","inventory.json"))
    files.update(OUT/"fx12"/name for name in ("routes.json","reads.json","more.json","limits.json",
                                             "files.json","code.json.gz"))
    return files


def audit():
    files=load()
    manifest={}
    for line in SUMS.read_text().splitlines():
        value,name=line.split("  ",1)
        p=ROOT/name
        check(p not in manifest and p.resolve()==p and p.is_relative_to(ROOT) and p.is_file() and
              sha(p)==value,"输入缺失或变更 "+name)
        manifest[p]=value
    missing=required()-set(manifest)
    check(not missing,"未封存的依赖 "+str(sorted(map(relative,missing))))
    docs={p:p.read_text() for p in manifest if p.parent==OUT and p.suffix==".md"}
    links=anchors=0
    for doc,text in docs.items():
        for link in re.findall(r'\]\(([^)]+)\)',text):
            target,_,key=link.partition("#")
            to=(OUT/target).resolve() if target else doc
            links+=1
            if key.startswith("L") and key[1:].isdigit():
                anchors+=1
                check(to in files and 0<int(key[1:])<=files[to].count(b"\n")+1,"源码位置不符 "+link)
            elif key:
                check(to in docs and ('id="'+key+'"' in docs[to] or "\n### "+key.upper()+"\n" in docs[to]),
                      "表内引用缺失 "+link)
            else:
                check(to in manifest or to in files or to in (HERE,SUMS),"表外引用缺失 "+link)
    read_index=read(OUT/"fx12/files.json")["files"]
    delta=read(OUT/"handoff.json")
    check(delta["baseline"]=="fx12" and delta["fixed_proven"] is False,"现场结果不能并入基线")
    for name,row in delta["files"].items():
        check(row["old"]==read_index.get(name) and row["old"]!=row["new"],"差异基线错误 "+name)
    for name in delta["words"]["added"]:
        check(re.search(r"(?<![a-z-])"+re.escape(name)+r"(?![a-z-])",docs[OUT/"ACCEPTANCE.md"]),
              "新入口未列复验条件 "+name)
    print("校验通过",len(manifest),"份输入和输出",links,"个文内引用",anchors,"个源码行定位",
          len(delta["words"]["added"]),"个现场新命令候选")


if __name__=="__main__":
    check(sys.platform=="darwin","仅限 macOS")
    audit()
