"""通过随包 Command 向指定宿主提交单次无项目、无工具对话。日志不输出账号、回话标识或回复。"""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import uuid

PROMPT = "Reply with exactly the two uppercase letters OK and nothing else."


def verify_turn(invoke, profile, family, expected, emit):
    if not __debug__ or family not in ("kimi-account", "deepseek-account", "fixture"):
        raise RuntimeError("未启用断言或目标不在本轮范围")
    provider, model = profile["providerID"], profile["id"]
    detail = invoke("model", provider, model)["profile"]
    assert detail["id"] == model and detail["providerID"] == provider and detail["model"] == profile["model"]
    online = invoke("catalog")["data"]
    route, = [p for p in online["providers"] if provider in (p["id"], p.get("routeID"))]
    assert route["id"] == provider
    live, = [m for m in online["models"] if m.get("providerID") == provider
             and model in (m["id"], m.get("name"), m.get("model"))]
    assert live["id"] == model and live["model"] == profile["model"]
    request = "q23-" + str(uuid.uuid4())
    emit(provider=family, catalog_matches=True, request_digest=hashlib.sha256(request.encode()).hexdigest())
    start = time.monotonic()
    # 只提交一次。任务未返回或越过观察期限都不能另起任务来覆盖未知结果。
    task = invoke("start", provider, model, request, PROMPT)["data"]["id"]
    assert task
    previous = None
    while True:
        item = invoke("status", task)["data"]
        assert item["id"] == task
        state = item["state"]
        if state != previous:
            emit(state=state if re.fullmatch("[a-z_]{1,32}", state) else "unknown",
                 elapsed=round(time.monotonic() - start, 3))
            previous = state
        if state not in ("queued", "running", "waiting_credential"):
            break
        if time.monotonic() - start > 150:
            raise TimeoutError("已停止观察，未自动取消或重发")
        time.sleep(.35)
    if state != "completed":
        issue = str(item.get("text", "")).lower()
        emit(reason=[t for t in ("timeout","quota","budget","credential","model","context","busy",
            "denied","authentication","offline","review","unavailable","cancel","429","403","401",
            "invalid","changed","connection","expired","incomplete","unknown") if t in issue])
        raise RuntimeError("该次请求未完成，未重发")
    assert item["bound_model_id"] == model and not item.get("bound_project_id")
    chat = item["chat_id"]
    assert chat and item.get("origin") == "command"
    assert item["text"].strip() == expected
    messages = invoke("messages", chat)["messages"]
    assert [(m["role"], m["content"].strip()) for m in messages] == [("user", PROMPT), ("assistant", expected)]
    assert invoke("actions", chat)["actions"] == []
    emit(response_matches=True, messages=len(messages), tool_actions=0, project=False, origin="command")
    return chat


def main():
    if not __debug__ or len(sys.argv) != 4 or sys.argv[2] not in ("kimi", "deepseek") or sys.argv[3] != "--one":
        raise SystemExit("仅允许显式提交一次 Kimi 或 DeepSeek 验收")
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import account
    assert account.folder == Path.home() / "Library/Application Support/Dunlin C"
    assert "DerivedData" in account.app.parts and account.app.parent.name == "Debug"
    subprocess.run(["/usr/bin/codesign","--verify","--strict","--deep",account.app], check=True)
    family = sys.argv[2] + "-account"
    target, inv, active = account.inventory()
    route, = [p for p in inv["providers"] if p["authentication"] == family]
    choices = [m for m in inv["models"] if m.get("providerID") == route["id"]]
    selected = next((m for m in choices if m["id"] == active), choices[0])
    assert account.family(selected["model"]) in (sys.argv[2], "moonshot")
    assert account.call(*target, "--revision", str(inv["revision"]), "provider-check", route["id"])["credential"] == "available"
    assert account.inventory() == (target, inv, active)
    account.emit(cli=account.digest(account.cli.read_bytes()), revision=inv["revision"], active=selected["id"] == active)
    verify_turn(lambda *a:account.call(*target,*a), selected, family, "OK", account.emit)
    assert account.inventory() == (target, inv, active)
    account.emit(configuration_unchanged=True)


if __name__ == "__main__":
    main()
