"""从 FX12 接手文本、人工逐项判据及真实参数回执交叉核对。"""
from collections import Counter, defaultdict
import re

from base import (APP, CMD, HERE, OLD, PRIOR, ROOT, cases, check, digest, read, relative, routing,
                  source, specs)
from tree import FX, load, select
from verify import STAGES, recordings, verify

GROUPS = {"对应","受限","宿主","系统","原生","终端","无此项","Compact","平台","范围外","缺口"}
ASSIGNED = {"F03":"记忆摘录保留","C05":"在途计划","B08":"在途权限","C02":"已排队原文","G01":"工具详情"}
MORE = dict(N01="E04 E08", N02="E11", N03="C09 C10", N04="F06", N05="H08",
            N06="H07 H10", N07="F04", N08="H01", N09="C03", N10="G06", N11="H08")
LIMITED = {"shell-set","shell-clear"}
CONTROL = re.compile(r"\b(?:Button|Toggle|Menu|Picker|TextField|TextEditor|Link|Commands|KeyboardShortcut|"
                     r"onTapGesture|accessibilityAction|NSButton|NSMenuItem|onDrop|fileImporter)\b")
OP = re.compile(r'"([a-z][a-zA-Z0-9_]*(?:\.[a-zA-Z0-9_-]+)+)\\?"')
CALL = re.compile(r"\b(dc_\w+)\s*\(")


def lines(name):
    return [x for x in (HERE/name).read_text().splitlines() if x and not x.startswith("#")]


def mac_surface(files):
    # 现场反向集合从实际 C 服务和 Swift 调用重新生成。旧表只分配归属，不限定可发现的词。
    shared={v for f,b in files.items() if relative(f).startswith(("desktop/","modules/"))
            for v in OP.findall(b.decode())}
    seen=defaultdict(list)
    panels={}
    for f,b in files.items():
        if APP not in f.parents or f.suffix!=".swift":
            continue
        text=b.decode()
        for matcher in (OP,CALL):
            for m in matcher.finditer(text):
                name=m.group(1)
                if matcher is CALL or name in shared:
                    seen[name].append([relative(f),text.count("\n",0,m.start(1))+1])
        kinds=Counter(CONTROL.findall(text))
        if kinds:
            check(f.stem not in panels, "面板重名 "+f.stem)
            panels[f.stem]=dict(file=relative(f),controls=dict(kinds))
    return dict(seen),panels


def classify(files,prior,rows):
    found,panels=mac_surface(files)
    known={k:v for k,v in prior["surfaces"].items() if "Swift" in v["locations"]}
    check(set(found)==set(known), "Swift 服务增删 "+str(sorted(set(found)^set(known))))
    for key,meta in known.items():
        check(meta["owner"] in rows or meta["owner"] in ("基础","事件","标识"), "前端分区缺失 "+key)
        check({loc[0] for loc in found[key]}==set(meta["locations"]["Swift"]), "Swift 调用文件变化 "+key)
    used=set()
    for line in lines("panels.txt"):
        label,*ids=line.split()
        check(label in panels and label not in used and ids and set(ids)<=set(rows),"控件分区无效 "+label)
        panels[label]["groups"]=ids
        used.add(label)
    check(used==set(panels),"未归类的 Swift 控件文件 "+str(sorted(set(panels)-used)))
    return {key:dict(group=known[key]["owner"], sites=found[key]) for key in sorted(found)},panels


def discover(forms):
    # 两个非 Mac 的保留词只用来核对共享注册前缀，绝不送给 Mac CLI。
    combined=forms+[("reserved","grants",name,name) for name in sorted(LIMITED)]
    registry=source.source(CMD/"desktop_features.inc")
    check(not source.discover(source.source(CMD/"main.c"),source.source(CMD/"desktop_options.inc"),registry,
                              source.features_from_tree(),combined),"存在未接线分组")
    return registry


def effects(locator):
    result={}
    selected={}
    for row in lines("handlers.txt"):
        file,*actions=row.split()
        check(ROOT/file in source.PINNED, "处理文件缺失 "+file)
        body=source.source(ROOT/file)
        for item in actions:
            match=re.search(r'(?:!strcmp|eq)\((?:operation|op),\s*"'+re.escape(item)+r'"\)',body)
            check(match and item not in selected,"处理位置不符 "+item)
            selected[item]=dict(file=file,line=body.count("\n",0,match.start())+1,symbol=item)
    for line in lines("effects.psv"):
        cmds,ops=line.split("|")
        found=[selected.get(item) or locator.locate("C",item) for item in ops.split()]
        check(cmds and found, "缺少服务入口 "+line)
        for cmd in cmds.split():
            check(cmd not in result,"重复命令 "+cmd)
            result[cmd]=found
    check(set(selected)<={v["symbol"] for group in result.values() for v in group},"未使用的处理位置")
    return result


def groups(prior,loc,contracts):
    answer={}
    check(contracts[0]=="编号|Mac到命令|命令到Mac|参数和权限|实际回执及未覆盖效果","逐项表头变化")
    for line in contracts[1:]:
        code,forward,reverse,gate,result=line.split("|")
        check(code in prior["matrix"] and code not in answer and forward in GROUPS and reverse in GROUPS
              and len(gate)>=10 and len(result)>=10,"无效或重复条目 "+code)
        old=prior["matrix"][code]
        names=[k for k in old["commands"] if k not in LIMITED]
        if code=="A11":
            names.append("session-migration")
        refs={}
        for label,part in [("mac","Swift"),("service","共享服务或边界")]:
            found=[]
            for ref in old["anchors"][part]:
                if part!="Swift" and code=="I04":
                    continue
                f=ROOT/ref["file"]
                check(f in source.PINNED,"锚点不在 Mac 范围 "+str(f))
                found.append(source.link(f,ref["symbol"]))
            refs[label]=found
        if code=="I04":
            refs["service"]=[loc.locate("Swift","ScreenshotCapture@Capture"),loc.locate("Swift","CredentialAndCallbacks@dc_macos_vault")]
        check(refs["service"] and (refs["mac"] or code[0] in ("J","K")), "缺少调用位置 "+code)
        flags=([code] if code in ASSIGNED else [])+[n for n,ids in MORE.items() if code in ids.split()]
        # 对照失败和外部条件分开。未取得真实操作回执的双向项不自动标通过。
        state="fail" if "缺口" in (forward,reverse) else "not_applicable" if not names and (
            forward in ("原生","系统","范围外","无此项") or code.startswith("K")) else "unverified"
        accept={"B02":"分别核原生与命令的有无项目、错模型、续问旧状态和实际落盘",
                "B09":"读取 supported=false，不得把保存偏好解释为正在运行",
                "I03":"真实窗口核输入法、回车、粘贴多行、拖放与辅助功能"}.get(code,old["acceptance"])
        answer[code]=dict(action=old["action"],forward=forward,reverse=reverse,gate=gate,receipt=result,status=state,
                          accept=accept,commands=names,flags=flags,**refs)
    check(set(answer)==set(prior["matrix"]), "逐项表缺少业务")
    for row in lines("review.psv"):
        code,view,key,leaf,item=row.split("|")
        answer[code]["mac"].append(loc.locate("Swift",view+"@"+key))
        answer[code].setdefault("detail",[]).append(source.link(CMD/leaf,item))
    return answer


def flow(cmd,group):
    anchors=source.entry_path(group,cmd)
    if group=="view":
        leaf=CMD/"desktop_views.inc"
        if '"'+cmd+'"' in source.source(leaf):
            anchors.append(source.link(leaf,'"'+cmd+'"'))
    if group in ("view","direct","task","edit","delivery"):
        return anchors
    f=CMD/("desktop_"+group+".inc")
    text=source.source(f)
    key=cmd[len("knowledge-"):] if group=="knowledge" else cmd.split("-",1)[1] if group=="prefs" else cmd
    hits=list(re.finditer('"'+re.escape(key)+'"',text))
    if hits:
        # 标识位置仅用于导航。help 单独检查，分派以执行返回的边界为准。
        anchors.append(source.link(f,'"'+key+'"'))
    return anchors


def correlate(name,item,operations,tested,related):
    # 同名命令可因实参数量或输入来源走不同服务。按词的样本不继承到具体形态。
    spec=item["spec"]
    op={"permissions":"permissions.get" if item["group"]=="view" else "permissions.set",
        "model":"config.resolve" if len(spec.split())==3 else "config.list",
        "attachment-add":"dc_attachment_stage" if "--stdin" in spec else "attachments.queueFile"}.get(name)
    refs=[r for r in operations if not op or r["symbol"]==op]
    check(refs,"参数分支缺少具体服务 "+spec)
    records=[i for i in related if tested[i-1]["spec"]==spec]
    return dict(item,services=refs,records=records)


def receipts(raw):
    observations=[]
    for cohort in ("reads","more","limits"):
        for i,r in enumerate(raw[cohort]["cases"]):
            args=r["spec"].split()
            if args[0] in {"--config","--permissions","--approval-default"}:
                check(r["spec"] in cases.INVALID and r["exit_code"]==64, "独立进程选项不得用于桌面命令")
                args=args[2:]
            call=routing.word(args)
            obj=r.get("reply",{})
            conditions=r.get("expected",{})
            row=dict(stage=cohort,number=i+1,cmd=call,spec=r["spec"],phase=r.get("phase","limits"),
                     user=r.get("identity","local"),rc=r["exit_code"],keys=sorted(obj),
                     checked=sorted(conditions),error="完整用法" if r.get("usage") else
                     obj.get("text","") if r["exit_code"] else "",digest=r["stdout_sha256"])
            observations.append(row)
    return observations


def inventory():
    frozen=load()
    select(frozen)
    prior=read(PRIOR)
    registry=discover(specs())
    raw=recordings()
    tools,forms,checks=verify(raw,registry)
    locator=source.Locator()
    tables=groups(prior,locator,lines("business.psv"))
    labels,panels=classify(frozen,prior,tables)
    ops=effects(locator)
    candidates={word for record in tables.values() for word in record["commands"]}
    check(set(ops)==candidates==set(forms), "双向表有遗漏 "+str((set(forms)^candidates)|(set(ops)^set(forms))))
    chains=source.chains()
    tested=receipts(raw)
    bycmd=defaultdict(list)
    for i,r in enumerate(tested,1):
        bycmd[r["cmd"]].append(i)
    check(set(bycmd)<=set(forms),"业务实测含未登记入口")
    actions={}
    for name,items in sorted(forms.items()):
        ids=[code for code,row in tables.items() if name in row["commands"]]
        points={}
        for r in items:
            points[r["group"]]=flow(name,r["group"])
        specific=[correlate(name,r,ops[name],tested,bycmd[name]) for r in items]
        actions[name]=dict(groups=ids,entry=points,operations=ops[name],forms=specific,records=bycmd[name])
    counts=dict(groups=len(tables),words=len(forms),forms=len(raw["routes"]["rows"]),panels=len(panels),
                status=dict(Counter(r["status"] for r in tables.values())),
                same_args=sum(any(tested[i-1]["rc"]==0 for i in item["records"])
                              for row in actions.values() for item in row["forms"]),
                swift=len(labels),swift_sites=sum(len(v["sites"]) for v in labels.values()),
                sections=len(list(routing.groups(registry))),files=len(frozen),
                routes=sum(1+int("pty" in row) for row in raw["routes"]["rows"]),cases=len(tested),
                exits=dict(Counter(str(r["rc"]) for r in tested)),success_words=len({r["cmd"] for r in tested if not r["rc"]}),
                success_args=len({r["spec"] for r in tested if not r["rc"]}),tested_words=len({r["cmd"] for r in tested}))
    return dict(baseline="fx12",system="macOS ARM64",tools=tools,groups=tables,actions=actions,receipts=tested,
                sites=labels,panels=panels,chains=chains,counts=counts,read_summary=checks,
                unequal=sorted(ASSIGNED)+sorted(MORE),parity="unverified")
