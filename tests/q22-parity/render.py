"""由同一清单生成人读表。逐项保留参数边界、正向证据和负向对照。"""
from collections import Counter
import json

from base import relative
from verify import STAGES


def cell(value):
    return str(value).replace("|","&#124;").replace("\n"," ")


def code(value):
    return "`"+cell(value)+"`"


def anchor(ref):
    label=ref["symbol"] if isinstance(ref,dict) else ref[0].split("/")[-1]
    file,line=(ref["file"],ref["line"]) if isinstance(ref,dict) else ref
    return "["+code(label)+" L"+str(line)+"](../../../"+file+"#L"+str(line)+")"


def join(values):
    return " · ".join(dict.fromkeys(values)) or "—"


def links(entries):
    return join(anchor(v) for v in entries)


def add(lines,*items):
    lines.append("| "+" | ".join(map(str,items))+" |")


def local(name, ident):
    return "["+ident+"]("+name+".md#"+ident.lower()+")"


def ids(names):
    return " ".join(local("MATRIX",name) for name in names)


def receipt(i):
    return "[R"+str(i)+"](RECEIPTS.md#r"+str(i)+")"


def figures(detail):
    positive=[i for i in detail if i[1]["rc"]==0]
    negative=[i for i in detail if i[1]["rc"]!=0]
    value=[]
    for records,label in [(positive,"成功"),(negative,"拒绝")]:
        if records:
            value.append(label+str(len(records))+" "+receipt(records[0][0]))
    return " · ".join(value) if value else "仅分派"


def matrix(d):
    lines=["# Mac 业务双向验收总表 · FX12", "",
           "先按编号看两个方向，再查看对应命令、调用位置和回执。点击 [参数表](COMMANDS.md) 可逐形态核对，"
           "[Swift 反查](SWIFT.md) 另列控件、服务和事件。缺口详见 [已分配](NOW.md) 和 [新增](NEW.md)。",
           "", "“对应”仅表示有同类操作路径，尚需按末列验收。受限表示仅部分场景相同。"
           "宿主、原生、系统、终端、独立 Compact 和平台限制各自列出，不记自动通过。"
           "成功或拒绝次数是关联命令的实际调用，跨行会重复，不是整组通过。"
           "定位以 [接手文本](fx12/files.json) 的行号为准。链接指向当前树，若行号已移请按符号和冻结文本定位。",
           "", "| 业务 | GUI → CLI | CLI → GUI | 参数、权限与回执 | 观察样本 |",
           "|---|---|---|---|---|"]
    for key,row in d["groups"].items():
        flags=" ".join(row["flags"])
        seen=[(i,r) for i,r in enumerate(d["receipts"],1) if r["cmd"] in row["commands"]]
        add(lines,"["+key+" "+cell(row["action"])+"](#"+key.lower()+")",row["forward"],row["reverse"],
            cell(row["gate"])+"。"+cell(row["receipt"]),code(row["status"])+" "+flags+" "+(figures(seen) if row["commands"] else "专属边界"))
    lines.extend(["","## 逐项定位与复验",""])
    for key,row in d["groups"].items():
        lines+=["### "+key,"","**"+cell(row["action"])+"**　GUI → CLI "+row["forward"]+"　CLI → GUI "+row["reverse"],"",
                "- Swift　"+links(row["mac"]),
                "- 命令　"+join("["+code(cmd)+"](COMMANDS.md#cmd-"+cmd+")" for cmd in row["commands"]),
                "- 服务或宿主　"+links(row["service"])]
        details=row.get("detail",[])+d["chains"].get(key,[])
        if details:
            lines.append("- 分支核对　"+links(details))
        lines+=["- 复验　"+cell(row["accept"]),""]
    return lines


def commands(d):
    lines=["# FX12 参数、分派与回执", "",
           "样例前加 `--desktop-data 私有目录 --identity 身份`。此页用于审计，样例中的摘要、路径和 ID 不能直接用于真实操作。"
           "HASH 表示 64 位十六进制，SHORT 表示 32 位，UUID 为合成队列标识，GOAL 为合成目标，ABS 为不存在的测试路径。"
           "参数阶段使用不存在的身份根，仅读取帮助、管道和无回答终端的拒绝点。"
           "末两列分别按完全相同的参数串和按命令词关联 [有身份的回执](RECEIPTS.md)。同参仅指参数串，身份、stdin 和库状态另核。"
           "同词对照可能来自其他分支，例如 permissions 的查询和更新，不算同参通过。",
           "", "同词的分派见入口列，服务是手工核对的关键路径。参数不同可能调用其中不同的分支。"
           "上游 owner 使用受限协议，不会把命令当作任意 C 操作转发。", "",
           "| 命令与分区 | 参数形态 | 实现入口和关键服务 | 管道 → 终端 | 同参数串 | 同词全部 |","|---|---|---|---|---|---|"]
    for cmd,row in d["actions"].items():
        for idx,item in enumerate(row["forms"]):
            mark=('<a id="cmd-'+cmd+'"></a>'+code(cmd)+" " if idx==0 else "")+ids(row["groups"])
            entry=row["entry"][item["group"]]
            end=" → ".join(str(item[k]["exit_code"])+" "+{"identity":"身份","terminal":"终端","owner":"宿主"}[item[k]["boundary"]]
                           for k in ("pipe","pty") if k in item)
            refs=[(n,d["receipts"][n-1]) for n in row["records"]]
            exact=[(n,d["receipts"][n-1]) for n in item["records"]]
            add(lines,mark,code(item["spec"]),anchor(entry[-1])+"<br>"+links(item["services"]),end,figures(exact),figures(refs))
    return lines


def swift(d):
    lines=["# Swift → 命令反查 · FX12","",
           "先列可见控件所在文件的人工分区，再列 Swift 直调 C 函数和同共享服务相交的字面量。"
           "事件、类型、协议、标识符不单独算业务。动态拼接、AppKit 委托、原生手势仍需结合人工分区检查。"
           "所有位置保存在 [机器清单](inventory.json)。","",
           "| Swift 文件 | 重点复核 | 控件关键词出现次数 |","|---|---|---|"]
    for stem,row in sorted(d["panels"].items()):
        add(lines,"["+stem+"](../../../"+row["file"]+")",ids(row["groups"]),
            " ".join(k+"×"+str(v) for k,v in sorted(row["controls"].items())))
    lines+=["","| 服务、调用或事件 | 所属 | 源码位置 |","|---|---|---|"]
    for name,row in d["sites"].items():
        group=row["group"]
        add(lines,code(name),ids([group]) if group in d["groups"] else group,links(row["sites"]))
    return lines


def observations(d):
    lines=["# 有身份的调用与反例 · FX12","",
           "每行是一条隔离实验，原始记录在对应 JSON 的 cases 数组中，序号从 1 开始。"
           "0 为该次调用返回成功，1 为服务或业务拒绝，64 为参数或终端条件，69 为身份、租约、宿主或版本守卫。"
           "字段列优先显示断言，未列字段不等于已验。对照明确要求拒绝时，非零码是预期现象。"
           "held 持有两把写租约，mismatch 错身份，cold 和 exclusive 为释放后回读，selection 改项目文件，after 复查终态。"
           "solo 是独立配置，pause 暂停自有提醒，offline-index 离线社区数据，limits 为边界实验。",
           "", "| 记录 | 阶段和身份 | 实际参数 | 退出码 | 核对字段或拒绝原因 |","|---|---|---|---|---|"]
    for i,r in enumerate(d["receipts"],1):
        text=cell(r["error"]) if r["rc"] else code(" ".join(r["checked"] or r["keys"]))
        add(lines,'<a id="r'+str(i)+'"></a>[R'+str(i)+"](fx12/"+r["stage"]+".json) #"+str(r["number"]),
            r["phase"]+" / "+r["user"],code(r["spec"]),r["rc"],text)
    return lines


def pages(d):
    out={n+".md":"\n".join(fn(d)).rstrip()+"\n" for n,fn in [("MATRIX",matrix),("COMMANDS",commands),
                                                              ("SWIFT",swift),("RECEIPTS",observations)]}
    out["inventory.json"]=json.dumps(d,ensure_ascii=False,sort_keys=True,separators=(",",":"))+"\n"
    return out
