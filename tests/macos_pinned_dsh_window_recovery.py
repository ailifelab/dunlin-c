"""签名 Copilot 的可选 Node 运行环境。新建隔离资料，仅改变本次解释器副本。"""
import json
import os
from pathlib import Path
import re
import shutil
import sys
import time

from cli_desktop_plugins import call, owner
from desktop_compatibility_engine import engine_copy
from macos_copilot_live import Copilot, configure
from macos_command_product import answer, project
from macos_pinned_dsh_install import check_package, pins


def press(app, key):
    assert app.run("press", key) == "0", key


def review(app, key, *markers):
    # 不代点授权。必须由当前终端操作者核对该次窗口的实际动作后指定按钮。
    assert sys.stdin.isatty()
    view = app.expect(key, *markers)
    print("REVIEW", *[line for line in view.splitlines()
                      if any(item in line for item in (key, *markers))], sep="\n", flush=True)
    action = input("核对本次隔离资料的指定操作，输入按钮名称 > ")
    assert action == key
    app.expect(key, *markers)
    press(app, action)


def ask(app, n):
    case = app.case
    prompt = f"普通问答核对 {n}。把序号 {n} 加十，只说结果。"
    marker = f"本轮结果为 {10+n}。"
    before = len(case.requests)

    def respond(messages, tools):
        assert messages[-1]["content"] == prompt and messages[-1]["role"] == "user"
        assert "context_search" in tools and not any(k.startswith("ext_") for k in tools)
        return answer(marker)

    case.respond = respond
    app.send(prompt)
    app.finish(marker)
    assert len(case.requests) == before + 1 and not case.reviews
    assert not case.query("SELECT name FROM tool_records")
    print("PASS core answer without available plugin runtime", n, flush=True)


def settings(app):
    app.run("front")
    press(app, "settings.open")
    app.expect("com_apple_SwiftUI_Settings_window", "DSH 兼容环境")
    press(app, "DSH 兼容环境")


def set_engine(app, path):
    view = app.expect("选择引擎与诊断信息", "compat.prepare")
    if "compat.node" not in view:
        press(app, "选择引擎与诊断信息")
    app.expect("compat.node")
    assert app.run("focus", "compat.node") == "0"
    assert app.run("set", "compat.node", str(path)) == "0"
    view = app.expect(str(path))
    assert any("compat.node" in row and str(path) in row for row in view.splitlines())
    press(app, "compat.prepare")


def engine_status(case):
    row, = case.query("SELECT desired,state,node,error FROM compatibility_environment")
    return row


def calls(case):
    return case.query("SELECT method,status FROM extension_calls WHERE package='dsh-catppuccin' ORDER BY rowid")


def active(app, activate):
    app.expect("兼容环境已就绪", "版本与服务检查通过", str(binary), limit=40)
    assert engine_status(app.case) == (1, "ready", str(binary), "")
    press(app, "插件")
    toggle = "plugin.enabled.dsh-catppuccin"
    menu = "plugin.tools.dsh-catppuccin"
    if activate:
        app.expect(toggle, "已停用", absent=(menu,))
        press(app, toggle)
        review(app, "信任并启用", "启用插件？", "dsh-catppuccin · 0.2.6+dunlin.3")
    view = app.expect(toggle, menu, "已启用", limit=40)
    assert re.search(re.escape(toggle) + r" .* 1\s*\n", view)
    title = "查看 Catppuccin 主题与已保存的选择"
    if title not in view:
        press(app, menu)
    app.expect(title)
    press(app, title)
    label = "命令：catppuccin_themes"
    view = app.expect("AXSheet", label, "AXTextArea")
    assert re.search(r"AXTextArea[^\n]*\{\}", view)
    press(app, "执行")
    view = app.expect("catppuccin-mocha", "/catppuccin/state", absent=("AXBusyIndicator",))
    result = view.split(label, 1)[1].split("AXWindow", 1)[0]
    payload = json.JSONDecoder().raw_decode(result[result.index("{"):])[0]
    assert payload["ok"] and payload["effectState"] == "reported"
    data = payload["data"]
    assert data["ok"] and data["route"] == "/catppuccin/state" and data["selected"] is None
    assert {item["name"] for item in data["themes"]} == {
        "catppuccin-" + n for n in ("latte", "frappe", "macchiato", "mocha")}
    press(app, "完成")
    app.expect(toggle, absent=("AXSheet",))
    print("PASS GUI registered and executed original theme", data, flush=True)


def exercise(app):
    case = app.case
    assert not shutil.which("node")
    with app.opened():
        ask(app, 1)
        settings(app)
        app.expect("当前状态：未开启", "compat.prepare")
        missing = case.base / "missing" / "node"
        directory = case.base / "directory" / "node"
        directory.mkdir(parents=True)
        inert = case.base / "node"
        inert.write_text("owned non-executable")
        for path in (missing, directory, inert):
            set_engine(app, path)
            app.expect("Node.js 路径不可用", "兼容环境准备失败", "可继续使用", "node_unavailable")
            assert engine_status(case) == (0, "faulted", "", "node_unavailable")
            assert not calls(case) and not list((case.state / "Compatibility").rglob("node"))
            print("PASS GUI refused", path, engine_status(case), flush=True)
        set_engine(app, binary)
        review(app, "compat.reuse", "这套环境可以直接使用", "已验证", str(binary))
        app.expect("兼容环境已就绪", str(binary), limit=40)
        assert engine_status(case) == (1, "ready", str(binary), "")
        print("PASS GUI prepared the selected owned copy", flush=True)
    # 只导入原始包，不在测试宿主中激活或代为接受其权限。
    with owner(case.state) as db:
        call(db, "extensions.assets", path=str(assets))
        assert not call(db, "extensions.restore")["failed"]
        row, = call(db, "extensions.import", path=str(tree))
        assert row["package"] == "dsh-catppuccin" and not row["enabled"]
        call(db, "extensions.quiesce")
    with app.opened():
        press(app, "chat.row.project-agent")
        settings(app)
        active(app, True)
    held = binary.rename(binary.with_name("held-owned-node"))
    before = calls(case)
    assert before.count(("catppuccin_themes", "reported")) == 1
    try:
        with app.opened():
            ask(app, 2)
            settings(app)
            app.expect("检测并恢复", "当前状态：等待恢复", "普通聊天、项目操作和内置功能可以正常使用",
                       absent=("兼容环境已就绪",))
            assert engine_status(case)[:3] == (1, "stopped", str(binary))
            press(app, "插件")
            app.expect("plugin.enabled.dsh-catppuccin", "等待重新启用",
                       absent=("plugin.tools.dsh-catppuccin", "plugin.fault.dsh-catppuccin"))
            assert case.query("SELECT enabled,runtime_instance FROM extension_bindings") == [(1, "")]
            assert not binary.exists() and calls(case) == before
            print("PASS missing saved copy preserves binding, unavailable commands and no fallback", flush=True)
        assert calls(case) == before
    finally:
        assert not binary.exists()
        held.rename(binary)
    with app.opened():
        press(app, "chat.row.project-agent")
        settings(app)
        active(app, False)
    rows = case.query("SELECT c.id,c.status,s.instance FROM extension_calls c "
                      "JOIN extension_native_scopes s ON s.call=c.id WHERE c.method='catppuccin_themes'")
    assert len(rows) == len({r[0] for r in rows}) == len({r[2] for r in rows}) == 2
    assert all(r[1] == "reported" for r in rows) and not case.query("SELECT package FROM extension_faults")
    assert not list((case.state / "Compatibility").rglob("node"))
    assert len(case.requests) == 2 and not case.errors and not case.reviews
    print("PASS cold restore with two independent receipts, no replay, no quarantine", rows)


if __name__ == "__main__":
    assert __debug__ and sys.platform == "darwin" and len(sys.argv) == 9
    os.umask(0o077)
    cli, lib, gui, ax, archives, originals, root, output = [Path(v).resolve() for v in sys.argv[1:]]
    repo = Path(__file__).resolve().parents[1]
    assert root.parent == repo / "build/mac-dsh-live" and not root.exists() and not output.exists()
    assert output.parent == repo / "reports/mac-live-20261226/dsh/gui-node"
    assets = gui.parents[1] / "Resources" / "ExtensionAssets"
    node = Path(shutil.which("node")).resolve(strict=True)
    tree = originals / "dsh-catppuccin-0.2.6"
    check_package(next(p for p in pins() if p["name"] == "dsh-catppuccin"), archives, tree)
    os.environ["DUNLIN_COMMAND_KEEP"] = str(root)
    with project("node-window") as case:
        binary = engine_copy(node, root / "runtime")
        configure(case)
        os.environ["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
        exercise(Copilot(case, gui, ax, output))
