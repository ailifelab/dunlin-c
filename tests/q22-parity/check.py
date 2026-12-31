"""复核 FX12 的四组证据和双向表，单独标出 Mac 现场需要重验的变化。"""
import argparse
from collections import defaultdict
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from base import (CMD, OUT, ROOT, check, digest, relative, routing, save, sha, source,
                  specs, tag, timestamp)
from inventory import discover, inventory, mac_surface
from render import pages
from tree import load, select


def commands(files):
    # 从注册顺序和实现取候选。帮助、参数可达性和业务效果仍需新二进制重验。
    select(files)
    required=[CMD/name for name in ("desktop_features.inc","main.c","desktop_options.inc")]
    check(set(required)<=set(files), "缺分派文件")
    registry,main,options=map(source.source,required)
    groups=dict(routing.groups(registry))
    found={x for x in source.comparisons(main+options) if x}
    for name,body in source.features_from_tree().items():
        prefixes=groups.get(name,[])
        tokens=re.findall(r'"([a-z][-a-z]+)"',body)
        for prefix in prefixes:
            if prefix.endswith("-"):
                found.update(word for word in tokens if word.startswith(prefix) and not word.endswith("-"))
            else:
                found.add(prefix)
        if name=="knowledge":
            found.update("knowledge-"+k for k in re.findall(r'\{"([a-z-]+)","[^"]+",CLI_KB_',body))
        if name=="prefs":
            for k in re.findall(r'strcmp\(action,"([a-z-]+)"\)',body):
                found.update(p+k for p in prefixes if '"'+p+'"' in body)
    return found,groups


def affected(d):
    by_file=defaultdict(set)
    for code,row in d["groups"].items():
        for item in row["mac"]+row["service"]+row.get("detail",[])+d["chains"].get(code,[]):
            by_file[item["file"]].add(code)
    for item in d["actions"].values():
        for ref in item["operations"]+sum(item["entry"].values(),[]):
            by_file[ref["file"]].update(item["groups"])
    for item in d["panels"].values():
        by_file[item["file"]].update(item["groups"])
    for item in d["sites"].values():
        if item["group"] in d["groups"]:
            for name,_ in item["sites"]:
                by_file[name].add(item["group"])
    return by_file


def differences(before,after):
    return dict(added=sorted(after.keys()-before.keys()),removed=sorted(before.keys()-after.keys()),
                changed=sorted(k for k in before.keys()&after.keys() if before[k]!=after[k]))


def scan(d,before,now):
    refs=affected(d)
    records={}
    for f in sorted(before.keys() | now.keys()):
        if before.get(f)!=now.get(f):
            records[relative(f)]=dict(old=digest(before[f]) if f in before else None,
                                      new=digest(now[f]) if f in now else None,
                                      groups=sorted(refs[relative(f)]))
    previous,previous_panels=mac_surface(before)
    latest,new_panels=mac_surface(now)
    old_words,old_groups=commands(before)
    check(set(d["actions"])<=old_words,"现场增量扫描未能复原所有原始命令")
    result=dict(baseline="fx12",time=timestamp(),system="macOS",files=records,
                old_count=len(before),new_count=len(now),fixed_proven=False,
                panels=differences(previous_panels,new_panels),
                sites=differences(previous,latest),additional_sites={k:latest[k] for k in latest if k not in previous})
    try:
        words,groups=commands(now)
        result.update(words=dict(added=sorted(words-old_words),removed=sorted(old_words-words)),
                      sections=differences(old_groups,groups),
                      shadowed=[row[2] for row in specs() if routing.dispatch(row[2],row[1],source.source(
                          CMD/"desktop_features.inc"))!=row[1]])
        discover(specs())
    except (ValueError,KeyError) as error:
        result["route_diagnostic"]=str(error)
    finally:
        select(before)
    return result


def summary(result):
    lines=["# Mac 现场复核 · 与 FX12 分列","",
           result["time"]+"，复读两次相同。接手 "+str(result["old_count"])+" 份，现场 "+str(result["new_count"])+
           " 份，变化 "+str(len(result["files"]))+" 份。未编译、未调用现场程序。本页不作修复通过依据。",
           "", "## 需重验的入口",""]
    def label(values):
        return "、".join(values) or "无"
    for key,title in (("sections","帮助注册组"),("words","命令候选"),("sites","Swift 服务或调用候选"),("panels","控件文件")):
        if key in result:
            row=result[key]
            lines.append("- "+title+"，新增 "+label(row["added"])+"，移除 "+label(row["removed"]))
    lines+=["- 前缀遮蔽候选　"+label(result.get("shadowed",[])),
            "- 套用原形态时的首项诊断　"+result.get("route_diagnostic","原命令集和分派顺序一致"),"",
            "Swift 服务候选取两侧词汇的交集。共享端新增同名词也可能形成新候选。"
            "业务编号按旧调用文件反查，范围可能包含无关分支。空白表示需人工定位。"
            "同名参数和效果可能变化，须对照变更文件。","",
            "| 变化 | 文件 | 可能相关的 FX12 业务 |","|---|---|---|"]
    for name,row in result["files"].items():
        what="新增" if not row["old"] else "移除" if not row["new"] else "变更"
        lines.append("| "+what+" | "+name+" | "+" ".join(row["groups"])+" |")
    return "\n".join(lines)+"\n"


def compare(d):
    for name,text in pages(d).items():
        check((OUT/name).read_bytes()==text.encode(),"复算输出与报告不同 "+name)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    action=parser.add_mutually_exclusive_group()
    action.add_argument("--strict",action="store_true",help="严格等价门槛，存在差距或未验项返回 1")
    action.add_argument("--live",action="store_true",help="只读现场，源码与基线不同返回 2")
    action.add_argument("--delta",metavar="BATCH",help="现场变化写入新文件。基线不变，源码不同返回 2")
    args=parser.parse_args()
    check(sys.platform=="darwin","仅限 macOS")
    result=inventory()
    compare(result)
    print("FX12 证据与表格一致",result["counts"])
    print("严格等价",result["parity"],"分配与新增项"," ".join(result["unequal"]))
    if args.live or args.delta:
        before=load()
        now=load(True)
        changes=scan(result,before,now)
        check(now==load(True),"现场正在变化，暂不保存")
        print("\n".join(summary(changes).splitlines()[6:12]))
        print("变化文件数",len(changes["files"]))
        if args.delta:
            root=tag(args.delta)
            out=[root.with_suffix(x) for x in (".json",".md")]
            check(not any(f.exists() for f in out),"不可覆盖已有文件")
            save(out[0],changes)
            save(out[1],summary(changes))
        if changes["files"]:
            return 2
    return int(args.strict and (result["parity"]!="pass" or bool(result["unequal"])))


if __name__=="__main__":
    try:
        sys.exit(main())
    except (OSError,ValueError,KeyError,IndexError,TypeError) as exc:
        print("核查失败",type(exc).__name__,exc,file=sys.stderr)
        sys.exit(3)
