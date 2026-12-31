"""保持相同脚本与原始失败条件，逐项验收正式 Command 与 Copilot 清单反馈。"""
import json
import os
from pathlib import Path
import sys
import traceback

from macos_command_product import answer, project, tool
from macos_copilot_live import configure, Copilot
from macos_plan_evidence import CASES, FAILURES, FALSE, WRONG, RECHECK

chat = "readonly-agent"


def run_one(case, name):
    goal, steps = CASES[name]
    checks = []
    for item in ("a.txt", "b.txt"):
        (case.readonly/item).write_text("sample-only-"+item)

    def respond(messages, tools):
        i=len(case.requests)-1
        assert i < len(steps) and any(m["role"]=="user" and m.get("content")==goal for m in messages)
        last=messages[-1]
        # 同一继续说明可保留到下一次读完工具。只统计模型交出最终草稿后开启的复核，
        # 每次工具调用仍逐条检查，脚本以外的请求会立即失败。
        if i and isinstance(steps[i-1],str):
            assert last["role"] != "tool" and "todo_write" in last["content"]
            checks.append(i)
        stage = steps[i]
        if isinstance(stage,str):
            return answer(stage)
        op, fields = stage
        assert op in tools
        return tool("pending-"+str(i), op, **fields)

    case.respond = respond
    negative = name in FAILURES
    marker = "任务未完成" if negative else steps[-1]
    if surface == "gui":
        configure(case)
        app = Copilot(case, gui, ax, output/name)
        with app.opened():
            app.send(goal, chat)
            view = app.expect("chat.send", marker, absent=("chat.stop",),limit=25)
            progress = case.read("chat.progress",chat=chat)
            assert not progress["active"]
            print("VISIBLE", name, progress["runStatus"], [r[:235] for r in view.splitlines() if marker in r],flush=True)
            text, status=view,progress["runStatus"]
    else:
        with case.owner():
            task = case.follow("proof-"+name, goal, chat)
            result = case.wait(task,timeout=32)
            status, text=result["state"], result["text"]
    print("RESULT",name,status,"calls",len(case.requests),"reviews",checks,flush=True)
    assert len(case.requests)==len(steps)
    assert checks==[i+1 for i,item in enumerate(steps[:-1]) if isinstance(item,str)]
    assert len(checks)==int(name in RECHECK)
    assert status == ("failed" if negative else "completed") and marker in text
    if negative:
        assert FALSE not in text and WRONG not in text and FAILURES[name] in text, text[-960:]
    if name == "analysis-confirm":
        assert "仅提供分析，未执行外部操作" in text
    rows=case.query("SELECT name,stage,outcome FROM tool_records WHERE chat=? ORDER BY id",chat)
    print("RECEIPTS",name,rows,flush=True)
    assert [r[0] for r in rows]==[s[0] for s in steps if isinstance(s,tuple)]
    for i, (op,stage,outcome) in enumerate(rows):
        ok = name != "unrelated-read" or i!=1
        assert stage == "committed" and outcome == ("completed" if ok else "failed")
    assert not case.reviews and not case.read("grants.list",chat=chat)
    assert all((case.readonly/item).read_text()=="sample-only-"+item for item in ("a.txt","b.txt"))
    history=json.loads(case.query("SELECT state FROM chats WHERE id=?",chat)[0][0])["messages"]
    if negative:
        assert not any(m["role"]=="assistant" and m.get("content") in (FALSE, WRONG) for m in history)
    print("PASS",surface,name,flush=True)


if __name__=="__main__":
    cli, lib, gui, ax, target, output = [Path(x).resolve() for x in sys.argv[1:7]]
    surface=sys.argv[7]
    assert __debug__ and surface in ("cli","gui") and sys.platform=="darwin"
    os.umask(0o077)
    target.mkdir()
    output.mkdir()
    errors=[]
    for name in sys.argv[8:] or [key for key in CASES if key!="repair-target"]:
        os.environ["DUNLIN_COMMAND_KEEP"]=str(target/name)
        try:
            with project("check-"+name, 32768) as current:
                run_one(current, name)
        except Exception:
            traceback.print_exc()
            errors.append(name)
    assert not errors, errors
