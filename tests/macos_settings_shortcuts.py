"""Open native settings shortcuts while the existing settings window is on another page."""
from pathlib import Path
import re
import sys
import subprocess
import time
from tempfile import TemporaryDirectory

from macos_chat_page_return import SDK, open_app, seed


SETTINGS = "com_apple_SwiftUI_Settings_window"
WORKSPACE = "workspace-AppWindow-1"


def exercise(ax, evidence, first_launch):
    def wait(predicate, label):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                if result := predicate():
                    return result
            except subprocess.CalledProcessError as error:
                if error.returncode != 6:
                    raise
                ax("front")
            time.sleep(.12)
        (evidence / "last.ax").write_text(ax("dump"))
        raise AssertionError(label)

    def press(label, role=None):
        if role:
            pattern = re.compile(r"^(\d+) " + role + r" .*? " + re.escape(label) + r" +(?:[01] )?help=", re.M)
            node = "#" + wait(lambda: pattern.search(ax("dump")), label)[1]
        else:
            wait(lambda: label in ax("dump"), label)
            node = label
        assert ax("press", node) == "0", label

    def on_page(title):
        def visible():
            tree = ax("dump")
            window = "AXWindow " + SETTINGS
            if tree.count(window) != 1 or ax("focused") != SETTINGS:
                return False
            body = tree.split(window, 1)[1].split("AXWindow ", 1)[0]
            return re.search(r"AXStaticText +" + re.escape(title) + r" help=", body)
        wait(visible, title)

    def workspace():
        if WORKSPACE in ax("dump"):
            ax("raise", WORKSPACE)
        else:
            ax("cycle-window")
        wait(lambda: ax("focused") == WORKSPACE, "workspace focus")

    def shortcut(label, title):
        press(label)
        on_page(title)
        print(f"PASS {label} → {title}", flush=True)

    def general():
        press("通用", "AXButton")
        on_page("通用")

    ax("front")
    press("settings.open")
    general()
    workspace()
    if first_launch:
        shortcut("onboarding.provider", "服务商")
        return
    press("chat.search")
    shortcut("检索设置…", "聊天检索")
    general()
    workspace()
    press("chat.row.owned-long")
    wait(lambda: "检查器" in ax("dump"), "project chat toolbar")
    if "inspector.modelSettings" not in ax("dump"):
        press("检查器")
    shortcut("inspector.modelSettings", "模型")
    general()
    workspace()
    press("project.settings.owned-project")
    press("协作与权限", "AXRadioButton")
    shortcut("查看授权记录", "授权记录")
    general()
    workspace()
    press("取消", "AXButton")
    press("identity.menu")
    assert ax("press", "管理身份…") == "0"
    on_page("身份与家庭")
    print("PASS 管理身份… → 身份与家庭", flush=True)

    for section in ("商店与来源", "Skills", "插件"):
        general()
        press(section, "AXButton")
        if section == "插件":
            press("添加插件", "AXMenuButton")
            assert ax("press", "打开插件商城") == "0"
        else:
            if section == "Skills":
                press("skills.shop")
            press("插件商城", "AXRadioButton")
        shortcut("查看兼容环境", "DSH 兼容环境")

    press("服务商", "AXButton")
    press("provider.add")
    press("provider.protocol")
    assert ax("press", "Responses") == "0"
    wait(lambda: "协议 Responses" in ax("dump"), "unsaved protocol selection")
    workspace()
    press("chat.search")
    press("检索设置…")
    press("继续编辑", "AXButton")
    wait(lambda: "协议 Responses" in ax("dump"), "retained draft")
    workspace()
    press("检索设置…")
    press("放弃更改", "AXButton")
    on_page("聊天检索")
    print("PASS retained unsaved edits on cancel, navigated on discard", flush=True)


if __name__ == "__main__":
    bundle, driver, output = (Path(arg).resolve() for arg in sys.argv[1:])
    assert bundle.is_relative_to(Path(__file__).resolve().parents[1] / "build")
    app = bundle / "Contents/MacOS/Dunlin Copilot"
    for first_launch in (True, False):
        evidence = output / ("onboarding" if first_launch else "workspace")
        evidence.mkdir(parents=True)
        with TemporaryDirectory(dir=bundle.parent) as temp:
            root = Path(temp)
            for name in ("data", "home", "tmp"):
                (root / name).mkdir(mode=0o700)
            if not first_launch:
                seed(SDK(app.with_name("Dunlin Copilot.debug.dylib")), root)
            with open_app(app, driver, root, evidence) as ax:
                exercise(ax, evidence, first_launch)
