"""在内存副本中逐项制造错误，验证检查器不会把缺口、漏项和拒绝变成通过。"""
from copy import deepcopy
from pathlib import Path
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
from check import compare, scan
from base import (APP, OUT, PRIOR, check, read, source, specs)
from inventory import classify, correlate, discover, groups, lines
from tree import load, select
from verify import check_inputs, check_limits, check_routes, extra_checks, primary, recordings


def test():
    frozen=load()
    select(frozen)
    raw=recordings()
    prior=read(PRIOR)
    matrix=read(OUT/"inventory.json")
    n=0

    def reject(title,action,reason):
        nonlocal n
        try:
            action()
        except ValueError as exc:
            check(reason in str(exc),"未按预期拒绝 "+title+" "+str(exc))
            print("拦截",title,str(exc)[:138])
            n+=1
            return
        raise ValueError("错误未被识别 "+title)

    reject("沿用 Q21 命令清单",lambda:discover(specs(False)),"workspace 未列 ['session-migration']")
    registry=discover(specs())
    print("补齐 session-migration 后分派通过",len(specs()))
    hijacked=registry.replace('{{"identity-"},cli_identities','{{"queue-","identity-"},cli_identities')
    check(hijacked!=registry,"没有构造遮蔽")
    reject("前缀遮蔽",lambda:check_routes(raw["routes"],hijacked),"前缀遮蔽")
    route=deepcopy(raw["routes"])
    route["rows"].pop()
    reject("漏参数",lambda:check_routes(route,registry),"形态")
    route=deepcopy(raw["routes"])
    route["rows"][0]["spec"]+=" first"
    reject("调换命令参数",lambda:check_routes(route,registry),"错位")
    route=deepcopy(raw["routes"])
    route["rows"][0]["pipe"]["exit_code"]=0
    reject("把身份拒绝改报成功",lambda:check_routes(route,registry),"管道边界")
    route=deepcopy(raw["routes"])
    next(r for r in route["rows"] if r["command"]=="queue-withdraw")["pipe"]["reason"]="terminal"
    reject("抹掉 N09 的通用语法错误",lambda:check_routes(route,registry),"N09")
    wrong=deepcopy(raw)
    wrong["reads"]["inputs"]["build/q21-fx11/libdunlin-test.dylib"]="0"*64
    reject("替换 SDK 摘要",lambda:check_inputs(wrong),"FX12 目标")
    wrong=deepcopy(raw)
    next(r for r in wrong["more"]["cases"] if r.get("usage"))["stderr_sha256"]="0"*64
    reject("将任意标准错误误作完整帮助",lambda:check_inputs(wrong),"错误输出变化")
    rows=lines("business.psv")
    loc=source.Locator()
    reject("删掉一组业务",lambda:groups(prior,loc,rows[:-1]),"逐项表缺少业务")
    reject("用重复项凑数",lambda:groups(prior,loc,rows+[rows[-1]]),"重复条目")
    fake=APP/"ReviewOnly.swift"
    surface={**frozen,fake:b'Button("example") {}'}
    reject("新增复用旧服务的控件",lambda:classify(surface,prior,matrix["groups"]),"未归类的 Swift")
    surface[fake]=b"dc_q22_absent()"
    reject("新增服务入口",lambda:classify(surface,prior,matrix["groups"]),"dc_q22_absent")
    drift=scan(matrix,frozen,surface)
    check(drift["sites"]["added"]==["dc_q22_absent"] and len(drift["files"])==1 and
          not drift["fixed_proven"], "增量分类错误")
    print("现场新增入口单列，修复仍待验收")
    wrong=deepcopy(raw["reads"])
    next(r for r in wrong["cases"] if r["phase"]=="mismatch")["exit_code"]=0
    reject("错身份放行",lambda:primary(wrong,raw["routes"]),"exit_code")
    wrong=deepcopy(raw["reads"])
    next(r for r in wrong["cases"] if r["phase"]=="exclusive" and r["spec"]=="plugin-catalog")["reply"]["extra"]=True
    reject("释放写者后结果分叉",lambda:primary(wrong,raw["routes"]),"释放后业务回执变化")
    wrong=deepcopy(raw["reads"])
    wrong["cold_changes"]=["desktop/conversations.sqlite"]
    reject("首读落盘",lambda:primary(wrong,raw["routes"]),"cold_changes")
    wrong=deepcopy(raw["more"])
    wrong["active_after"]=wrong["active_before"]
    reject("暂停后仍在活动页",lambda:extra_checks(wrong),"暂停页")
    wrong=deepcopy(raw["more"])
    wrong["queued"][0]["text_sha256"]="1"*64
    reject("队列原文不匹配",lambda:extra_checks(wrong),"队列正文")
    wrong=deepcopy(raw["more"])
    wrong["cases"][-1]["changes"]=["desktop/conversations.sqlite"]
    reject("社区导入后插件列表读发生写入",lambda:extra_checks(wrong),"持久状态变化")
    wrong=deepcopy(raw["more"])
    wrong["cases"][-3]["reply"]["sources"][0]["repository"]="unexpected"
    reject("社区来源普通投影意外改变",lambda:extra_checks(wrong),"离线索引投影有变")
    wrong=deepcopy(raw["more"])
    next(r for r in wrong["cases"] if "helper-cancel" in r["spec"])["reply"]["text"]="try again"
    reject("辅助请求不说明终端要求",lambda:extra_checks(wrong),"辅助请求缺终端")
    wrong=deepcopy(raw["limits"])
    wrong["memory"]["lines"]=1
    reject("多行被截断",lambda:check_limits(wrong),"多行更正")
    wrong=deepcopy(raw["limits"])
    wrong["cases"][1]["reply"]["config"]={}
    reject("普通配置回包暴露私有字段",lambda:check_limits(wrong),"配置回执")
    wrong=deepcopy(raw["limits"])
    wrong["cases"][4]["input_bytes"]=1048575
    reject("大目录缩小至阈内",lambda:check_limits(wrong),"目录大小")
    wrong=deepcopy(raw["limits"])
    wrong["cases"][4]["spec"]=wrong["cases"][3]["spec"]
    reject("重复小目录确认摘要",lambda:check_limits(wrong),"未绑定")
    wrong=deepcopy(raw["limits"])
    wrong["cases"][-1]["reply"]["sources"][0]["revision"]=1
    reject("共享服务验签后未读回新版本",lambda:check_limits(wrong),"版本回读")
    wrong=deepcopy(matrix)
    wrong["groups"]["C09"]["reverse"]="对应"
    reject("把暂停页缺口标成对应",lambda:compare(wrong),"报告不同")
    permissions=matrix["actions"]["permissions"]
    view,edit=permissions["forms"]
    check(view["records"] and not edit["records"],"不能把查询样本记为设置样本")
    reject("给写分支绑定读服务",lambda:correlate("permissions",edit,view["services"],
          matrix["receipts"],permissions["records"]),"缺少具体服务")
    print("反例全部按预期拒绝",n)


if __name__=="__main__":
    check(sys.platform=="darwin","仅面向 macOS")
    test()
