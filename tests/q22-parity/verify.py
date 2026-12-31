"""从固定规范和原始观察重新计算结果。身份拒绝只作路由证据。"""
from collections import Counter
import json
import re
from base import (FIRST, HERE, ROOT, cases, check, dependencies, digest, probe, read,
                  relative, routing, sha, specs)
from tree import FX
from extra import more_cases, wire
from boundaries import ARCHIVE, check_batch, check_members
from evidence import boundary, private, verify_reads

STAGES = ("routes", "reads", "more", "limits")
SIGNATURES = ROOT / "reports/q21/mac/xcode-fx12.log"
ARCHIVE_REF = ROOT / "reports/q21/mac/fx12T/results.json"


def recordings(folder=FX):
    return {key:read(folder/(key+".json")) for key in STAGES}


def check_inputs(data):
    tools = {}
    for line in FIRST.read_text().splitlines()[:2]:
        value, name = line.split(" ",1)
        tools[name] = value
    host = next(k.split("Contents/MacOS/dunlin")[0] for k in tools if k.endswith("Contents/MacOS/dunlin"))
    for line in SIGNATURES.read_text().splitlines():
        if "  Contents/" not in line:
            continue
        value, name = line.split("  ",1)
        if name.endswith(("/dunlin","/Dunlin Copilot.debug.dylib","/Dunlin Copilot")):
            if host+name in tools:
                check(value == tools[host+name], "签名程序摘要不一致")
            tools[host+name] = value
    check(len(tools)==5, "签名主程序、实现或助手缺失")
    previous=read(ARCHIVE_REF)
    check(previous["stable"] is True and previous["platform"].startswith("macOS-")
          and previous["cli_sha256"]==tools[host+"Contents/MacOS/dunlin"]
          and previous["sdk_sha256"]==tools["build/q21-fx11/libdunlin-test.dylib"],"FX12 原套件程序与本轮不一致")
    check(len(previous["tests"])==8 and all(t["exit"]==0 and sha(ARCHIVE_REF.parent / t["log"])==t["log_sha256"]
          for t in previous["tests"]), "原 FX12 对照日志缺失或不完整")
    for stage, doc in data.items():
        check(not doc["errors"] and doc["system"]=="Darwin" and doc["arch"]=="arm64", "运行未完整结束")
        if stage!="limits":
            check(doc["exit"]==0 and not doc["failed"], "记录包含失败")
        sources = dependencies() + [HERE/("limits.py" if stage=="limits" else "collect.py")]
        if stage=="more":
            sources.append(HERE/"extra.py")
        if stage=="limits":
            sources.extend([HERE.parent/p for p in ("desktop_catalog_bundle_fixture.py","fixture_ed25519.py")])
        expected = {relative(f):sha(f) for f in sources}
        check(doc["inputs"] == {**expected, **tools}, "采集器、依赖或 FX12 目标不符 "+stage)
    usage=digest((data["routes"]["help"].rstrip()+"\n").encode())
    for stage in ("reads","more"):
        for row in data[stage]["cases"]:
            check(row["stderr_sha256"]==(usage if row.get("usage") else digest(b"")),
                  "帮助、警告或错误输出变化 "+row["spec"])
            if row.get("usage"):
                check(row["exit_code"]==64 and row["stdout_sha256"]==digest(b"") and
                      (row["spec"] in cases.INVALID or row["spec"]=="permissions first request active-run"),
                      "帮助不能充当回包 "+row["spec"])
    return tools


def check_routes(route, registry):
    manifest = specs()
    check(len(manifest)==len(route["rows"]) and digest(route["help"].encode())==route["help_sha256"],
          "参数形态或帮助摘要不同")
    outcomes = Counter()
    commands = {}
    for (platform, group, cmd, spec), row in zip(manifest,route["rows"]):
        check((group,cmd,spec)==(row["group"],row["command"],row["spec"]), "命令或分组错位 "+spec)
        check(routing.dispatch(cmd,group,registry)==group and routing.help_mentions(route["help"],cmd),
              "帮助不含入口或遭到前缀遮蔽 "+spec)
        first = boundary(row["pipe"],cmd,False)
        check(first in ("identity","terminal","owner") and first==row["pipe"]["boundary"], "管道边界异常 "+spec)
        check(("pty" in row)==(first=="terminal"),"缺少终端对照 "+spec)
        end = boundary(row["pty"],cmd,True) if "pty" in row else first
        check(end==row.get("pty",row["pipe"])["boundary"] and end!="unexpected","终端边界异常 "+spec)
        if end=="terminal":
            check(cmd.startswith("account-") and "same foreground terminal" in row["pty"]["reason"],
                  "前台终端要求变化")
        if cmd=="queue-withdraw":
            check(row["pipe"]["reason"]=="invalid online queue command, use --help for arguments" and end=="identity",
                  "N09 原始对照缺失")
        outcomes[end]+=1
        commands.setdefault(cmd,[]).append(row)
    check(outcomes==route["ends"]=={"terminal":7,"identity":413,"owner":1} and len(commands)==381,
          "FX12 参数路由不完整")
    return commands


def primary(reads, route):
    check(reads["help"]==route["help"] and reads["help_sha256"]==route["help_sha256"], "两组帮助不一致")
    counts=Counter(r["phase"]+"/"+r["status"] for r in reads["cases"])
    result=verify_reads(dict(reads,counts=dict(counts),exit_code=reads["exit"]))
    check(not result["failed"] and not result["writes"] and len(result["held_ok"])==101, "持锁失败或首次写入")
    check(result["omitted"] is True and reads["references"]["omitted"]==reads["references"]["current"],
          "底层旧协议省略选择的结果与显式空选择混淆")
    held={}
    for r in reads["cases"]:
        if r["phase"]=="held" and not r["exit_code"]:
            held[r["spec"]]=r["reply"]
        if r["phase"] in ("cold","exclusive","after"):
            before,after=held[r["spec"]].copy(),r["reply"].copy()
            if r["spec"]=="schedule-due later":
                check(after.pop("asOfMs")>=before.pop("asOfMs")>0, "到期页缺少查询时刻")
            check(before==after,"释放后业务回执变化 "+r["spec"])
    return result


def extra_checks(data):
    check(data["route_support"]==[1,0],"独立用量能力不符")
    todo=[]
    def add(phase,spec,expected=None,code=0,identity="local",body=b"",writes=False):
        todo.append((phase,spec,expected or {},code,identity,digest(body),writes))
    add("solo","model solo",{"profile.id":"solo","profile.providerID":"","revision":1})
    for cmd in ("provider-check","provider-usage","provider-test"):
        add("solo","--revision 1 "+cmd+" solo",{"text":"provider unavailable or invalid"},1)
    add("solo","--revision 1 discover solo",{"text":"saved provider unavailable"},69)
    for spec,fields in more_cases().items():
        body=ARCHIVE if spec=="--stdin transcript-preview" else b""
        add("held",spec,fields,body=body)
        add("held",spec,code=69,identity="other",body=body)
    for spec in ("knowledge-index-quota 8192","knowledge-index-sweep","knowledge-index-rebuild","session-migration first",
                 "--revision 1 session-migration","plan-mode first on active-run","permissions first request active-run",
                 "queue-list buffer text","history-tool first 1 text","--revision 1 helper-run "+"b"*32,
                 "--revision 1 helper-cancel "+"b"*32):
        add("held",spec,code=64)
    first,=data["active_before"]
    check(first["state"]=="active" and first["revision"]==1 and first["targetMs"]>0 and
          re.fullmatch(r"schedule-[0-9a-f]{32}",first["id"]), "缺活动任务")
    check(data["active_after"]==[] and data["paused_after"]==[dict(first,state="paused",revision=2)],
          "暂停页或原活动页不同")
    check(data["queued"]==[dict(id=cases.QUEUE,version=digest(cases.CAPTION.encode()),
                                  text_sha256=digest(cases.CAPTION.encode()))], "队列正文来源有误")
    target="later "+first["id"]+" "+str(first["targetMs"])
    pause="--revision 1 schedule-pause "+target
    add("held",pause,code=69)
    add("pause",pause,{"schedule.id":first["id"],"schedule.targetMs":first["targetMs"],"schedule.revision":2,
                       "schedule.state":"paused"},writes=True)
    add("pause",pause,code=69)
    add("pause","--revision 2 schedule-enable "+target,code=64)
    add("pause","schedules later",{"schedules":[],"has_more":False})
    add("pause","schedule-paused later",{"schedules.0."+k:v for k,v in data["paused_after"][0].items()})
    add("pause","schedule-history later",{"receipts":[],"has_more":False})
    raw=wire(dict(format=1,plugins=[dict(name="owned-q22",title="PRIVATE_TITLE",
             repository={"url":"https://example.invalid/data"},install="PRIVATE_ACTION")]))
    op="--stdin plugin-community-import owned "+digest(raw)+" confirm-index"
    add("offline-index","plugin-community-list",{"sources.2.id":"owned","sources.2.entries":[]})
    add("offline-index",op,code=69,identity="other",body=raw)
    add("offline-index",op,code=64,body=b"{}")
    add("offline-index",op,{"sources.0.id":"owned","sources.0.entries":["owned-q22"]},body=raw,writes=True)
    imported=data["cases"][-3]["reply"]["sources"][0]
    check(imported["updatedAt"]>0 and set(imported)=={"updatedAt","entries","id"}
          and imported["entries"]==["owned-q22"],"缺少导入时间或离线索引投影有变")
    add("offline-index","plugin-community-list",{"sources.2":imported})
    add("offline-index","plugin-list",{"plugins":[]})
    check(len(todo)==len(data["cases"])==69,"新增业务用例缺失")
    for want,row in zip(todo,data["cases"]):
        phase,spec,fields,code,identity,body,writing=want
        check((row["phase"],row["spec"],row["expected"],row["exit_code"],row["identity"],
              row["input_sha256"])==want[:-1] and row["expected_exit"]==code and row["status"]=="pass",
              "新增用例错位 "+spec)
        check(row["changes"]==(["desktop/conversations.sqlite"] if writing else []),"持久状态变化 "+spec)
        private(row,spec,code)
        if spec=="permissions first request active-run":
            check(row.get("usage") and "reply" not in row and row["stdout_sha256"]==digest(b""), "应拒绝多余参数")
            continue
        obj=row["reply"]
        probe.validate_result(spec,obj,code,fields)
        probe.fields_are(obj,fields)
        if not code:
            if spec=="sessions 0 10":
                check_members(obj)
            if spec=="session-delete-batch preview":
                check_batch(obj)
            if spec=="session-migration":
                check(obj["created"]>0, "缺少迁移初始化时刻")
            if spec=="shell-status first":
                check(obj["supported"] is False and obj["enabled"] is False, "持久会话不应可用")
            if spec=="command-environment-status":
                probe.fields_are(obj,{"local.available":False,"local.reason":"unsupported_host","backend":"unavailable"})
        elif code==64 and "helper-" in spec:
            check("terminal" in obj["text"],"辅助请求缺终端提示")


def check_limits(data):
    rows=data["cases"]
    check(len(rows)==7 and [r["exit_code"] for r in rows]==[64,0,0,0,64,0,0],"边界证据缺失")
    text=digest("PRIVATE_新第一行\n第二行".encode())
    check(rows[0]["spec"]=="--revision 1 --stdin knowledge-memory-edit owned" and rows[0]["input_sha256"]==text
          and data["memory"]==dict(revision=2,lines=2,text_sha256=text), "多行更正证据不符")
    a,b=rows[1:3]
    watch=data["plugin"]
    check(a["spec"]==b["spec"] and a["spec"].startswith("plugin-config ") and a["reply"]==b["reply"]
          and set(a["reply"])=={"package","version","source","hash","identity"} and
          watch==dict(keys=["color","label"],hash=a["reply"]["hash"],active=False), "配置回执差异缺失")
    small,big=rows[3:5]
    cat=data["catalog"]
    check(small["input_bytes"]<1048576<big["input_bytes"]<=4194304 and
          cat==dict(sha256=big["input_sha256"],bytes=big["input_bytes"],entries=310,versions=1860,
                    algorithm="Ed25519",revision=2),"目录大小或来源有误")
    for row in (small,big):
        check(row["spec"]=="--stdin plugin-source-verify owned "+row["input_sha256"]+" confirm-verify",
              "确认未绑定原始输入")
    check([r["reply"]["sources"][0]["revision"] for r in (small,rows[-2],rows[-1])]==[1,1,2] and
          all(r["spec"]=="plugin-catalog" for r in rows[-2:]),"签名版本回读有误")
    for i,row in enumerate(rows):
        check(re.fullmatch("[0-9a-f]{64}",row["stdout_sha256"]) and
              (row["input_bytes"]>0 if i in (0,3,4) else
               row["input_bytes"]==0 and row["input_sha256"]==digest(b"")), "边界实验输入或输出摘要异常")
        check(not row["changes"] if i!=3 else bool(row["changes"]), "目录持久变更不符")
        check("PRIVATE_" not in json.dumps(row["reply"]), "私密值越界")
        probe.validate_result(row["spec"],row["reply"],row["exit_code"],{})


def verify(data,registry):
    tools=check_inputs(data)
    commands=check_routes(data["routes"],registry)
    detail=primary(data["reads"],data["routes"])
    extra_checks(data["more"])
    check_limits(data["limits"])
    return tools, commands, detail
