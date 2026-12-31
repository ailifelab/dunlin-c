#!/usr/bin/env python3
"""在独占的 X11/Wayland、D-Bus 和临时身份里检查真实 GTK 设置与本地目录。"""
import argparse
import ctypes
import http.server
import json
import os
from pathlib import Path
import socketserver
import subprocess
import tempfile
import threading
import time

import pyatspi

from native_backend import visible, wait_for, walk

PROMPT = "QA20 local draft"
ANSWER = "GTK model route verified"


class Catalog(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    status = 200
    requests = 0
    unexpected = False
    chat_enabled = False
    replies = 0


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def has_auth(self):
        # 免密夹具拒绝所有受支持的密钥头，包括空值。日志不输出头内容。
        return any(name in self.headers for name in (
            "Authorization", "Proxy-Authorization", "X-API-Key", "X-Goog-Api-Key", "X-Dsh-Auth-Token", "Api-Key"))

    def do_POST(self):
        # 仅允许显式的聊天专项在点击发送后访问此回环夹具，响应中没有工具调用。
        if (not self.server.chat_enabled or self.server.replies or self.path != "/v1/chat/completions"
                or self.has_auth()):
            self.server.unexpected = True
            self.send_error(405)
            return
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        users = [m["content"] for m in request["messages"] if m["role"] == "user"]
        if request["model"] != "WIRE-22" or users != [PROMPT] or request.get("reasoning_effort") != "high":
            self.server.unexpected = True
            self.send_error(400)
            return
        self.server.replies += 1
        delta = dict(role="assistant", content=ANSWER)
        data = ("data: " + json.dumps(dict(
            choices=[dict(index=0, delta=delta, finish_reason="stop")],
            usage=dict(prompt_tokens=1200, completion_tokens=30)))
                + "\n\ndata: [DONE]\n\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path != "/v1/models" or self.has_auth():
            self.server.unexpected = True
            self.send_error(400)
            return
        self.server.requests += 1
        if self.server.status == 0:
            # 主动关闭本次回环连接，验证传输失败不会被误报为密钥过期。
            self.close_connection = True
            return
        models = [dict(id="WIRE-%02d" % i, name="Fixture %02d" % i,
                       context_window=8192, reasoning_capabilities=["levels"])
                  for i in range(23)]
        data = json.dumps(dict(data=models) if self.server.status == 200 else {}).encode()
        self.send_response(self.server.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class Registry:
    def __init__(self, library, data):
        self.lib = ctypes.CDLL(str(library.resolve()))
        pointer, string = ctypes.c_void_p, ctypes.c_char_p
        for name, inputs, output in [
            ("dc_identity_open", [string], pointer),
            ("dc_identity_request", [pointer, string], pointer),
            ("dc_identity_close", [pointer], None),
            ("dc_read_view", [string, string], pointer),
            ("dc_free", [pointer], None),
        ]:
            func = getattr(self.lib, name)
            func.argtypes = inputs
            func.restype = output
        data.mkdir(mode=0o700)
        handle = self.lib.dc_identity_open(os.fsencode(data))
        assert handle
        try:
            items = self.decode(self.lib.dc_identity_request(handle, b'{"op":"list"}'))
            self.identity = os.fsencode(next(item["directory"] for item in items if item["selected"]))
        finally:
            self.lib.dc_identity_close(handle)

    def decode(self, raw):
        assert raw
        try:
            result = json.loads(ctypes.string_at(raw))
            assert result["ok"], result.get("error")
            return result["data"]
        finally:
            self.lib.dc_free(raw)

    def snapshot(self):
        return self.decode(self.lib.dc_read_view(self.identity, b'{"op":"config.list"}'))


def exercise(app, process, catalog, registry, args):
    layout = args.layout_dir

    def x11(*args):
        return subprocess.check_output(["xdotool"] + list(args), timeout=6).decode("utf-8").strip()

    def narrow(frame):
        if not layout:
            return
        window = x11("search", "--all", "--onlyvisible", "--pid", str(process.pid), "--name", "^" + frame.name + "$")
        assert window.isdigit(), window
        x11("windowsize", window, "980", "700", "windowmove", window, "25", "25")
        time.sleep(.3)
        rect = frame.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
        print("窄窗口", frame.name, rect.width, rect.height, flush=True)
        assert rect.width <= 988 and rect.height <= 732, (frame.name, rect)

    def short_editor(frame, name):
        if not layout:
            return
        window = x11("search", "--all", "--onlyvisible", "--pid", str(process.pid), "--name", "^" + frame.name + "$")
        assert window.isdigit(), window
        x11("windowsize", window, "520", "248")
        time.sleep(.3)
        save = node("保存", "push button", frame)
        cancel = node("取消", "push button", frame)
        capture(frame, name, save, cancel)
        bounds = frame.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
        assert bounds.height <= 280 and save.getState().contains(pyatspi.STATE_SENSITIVE), bounds

    def capture(frame, name, *controls):
        if not layout:
            return
        import gi
        gi.require_version("Gdk", "3.0")
        from gi.repository import Gdk
        Gdk.init([])
        x11("mousemove", "10", "10")
        time.sleep(.25)
        bounds = frame.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
        print("画面", name, bounds.x, bounds.y, bounds.width, bounds.height, flush=True)
        # 只截取隔离桌面里本次应用的指定窗口，不采集全屏或其他进程。
        root = Gdk.get_default_root_window()
        assert 0 <= bounds.x < bounds.x + bounds.width <= root.get_width(), bounds
        assert 0 <= bounds.y < bounds.y + bounds.height <= root.get_height(), bounds
        pixbuf = Gdk.pixbuf_get_from_window(root, bounds.x, bounds.y, bounds.width, bounds.height)
        assert pixbuf
        pixbuf.savev(str(layout / (name + ".png")), "png", [], [])
        for control in controls:
            rect = control.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
            assert bounds.x <= rect.x < rect.x + rect.width <= bounds.x + bounds.width, (control.name, rect)
            assert bounds.y <= rect.y < rect.y + rect.height <= bounds.y + bounds.height, (control.name, rect)

    def wait(label, predicate):
        try:
            return wait_for(lambda: predicate() or None, process, label)
        except RuntimeError:
            if os.environ["GDK_BACKEND"] == "x11":
                # 仅打印本次测试启动进程的窗口标题，和辅助功能窗口树交叉核对。
                windows = subprocess.run(["xdotool", "search", "--onlyvisible", "--pid", str(process.pid)],
                                         stdout=subprocess.PIPE, timeout=5)
                titles = []
                for window in windows.stdout.decode("ascii", "replace").splitlines():
                    if window.isdigit():
                        title = subprocess.run(["xdotool", "getwindowname", window], stdout=subprocess.PIPE, timeout=5)
                        titles.append(title.stdout.decode("utf-8", "replace").strip())
                print("X11 可见窗口", titles, flush=True)
            print("焦点轨迹", label, [(w.getRoleName(), w.name) for w in walk(app)
                    if visible(w) and w.getState().contains(pyatspi.STATE_FOCUSED)], flush=True)
            print("AT-SPI 窗口", [(w.name, w.getRoleName(), visible(w),
                                    w.getState().contains(pyatspi.STATE_MODAL)) for w in app], flush=True)
            print("控件", [(w.getRoleName(), w.name) for w in walk(app)
                         if visible(w) and w.name and w.getRoleName() not in ("text", "password text")][-90:],
                  flush=True)
            print("目录请求次数", catalog.requests, flush=True)
            print("聊天回包次数", catalog.replies, "非预期请求", catalog.unexpected, flush=True)
            raise

    def match(name, role=None, root=None):
        return next((w for w in walk(root if root is not None else app)
                     if w.name == name and (not role or w.getRoleName() == role)
                     and visible(w)), None)

    def node(name, role=None, root=None):
        return wait((role or "") + " " + name, lambda: match(name, role, root))

    def editor(title):
        def find():
            for window in app:
                if window.name == title and visible(window) and window.getState().contains(pyatspi.STATE_MODAL):
                    if match("取消", "push button", window) and match("保存", "push button", window):
                        return window
            return None
        return wait("独立模态编辑窗口 " + title, find)

    def click(name, root=None, role=None):
        if layout and root is not None:
            # 窄窗口的操作可能位于外层滚动区域下方。先用焦点滚动，再检查可见性和点击。
            for target in walk(root):
                if target.name == name and target.getRoleName() == (role or "push button"):
                    target.queryComponent().grabFocus()
                    time.sleep(.25)
                    break

        def actionable():
            for w in walk(root if root is not None else app):
                if w.name != name or (role and w.getRoleName() != role) or not visible(w):
                    continue
                try:
                    if w.getState().contains(pyatspi.STATE_SENSITIVE) and w.queryAction().nActions:
                        return w
                except NotImplementedError:
                    continue
            return None
        button = wait(name, actionable)
        print("点击", name, button.getRoleName(), flush=True)
        opens_modal = name in ("添加服务商", "参数…", "在此服务商下手动添加模型…", "使用模型")
        if opens_modal and os.environ["GDK_BACKEND"] == "x11" and not args.atspi_only:
            # 避免 GTK 3 的同步模态循环阻塞辅助功能动作所在的 D-Bus 调度。
            # 在独占 X11 会话里用窗口的真实按钮位置点击，仍由 AT-SPI 检查结果。
            rect = button.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
            assert rect.width > 0 and rect.height > 0, name
            x11("mousemove", str(rect.x + rect.width // 2), str(rect.y + rect.height // 2), "click", "1")
        else:
            assert button.queryAction().doAction(0), name
        # GTK 的辅助功能动作从空闲回调派发，等队列消费后重新读取顶层窗口。
        time.sleep(.2)

    def fill(name, value, root=None):
        widget = node(name, "text", root)
        widget.queryEditableText().setTextContents(value)
        wait(name + " 内容", lambda: widget.queryText().getText(0, -1) == value)

    def selected(name):
        return node(name, "check box").getState().contains(pyatspi.STATE_CHECKED)

    def expect_page(page):
        return node("第 %d / 3 页 · 共 23 个模型" % page, "label")

    def settings():
        return node("Dunlin Copilot 设置", "frame")

    click("新聊天")
    main = node("Dunlin Copilot", "frame")
    narrow(main)
    if layout:
        capture(main, "01-chat", node("切换模型…"), node("发送"))
    if args.direct_settings or args.probe_save:
        click("设置…")
        click("服务商", settings())
    else:
        click("切换模型…")
    node("添加服务商", "push button", settings())
    narrow(settings())
    assert not catalog.requests
    print("PASS 进入服务商设置，没有后台模型请求", flush=True)
    click("添加服务商", settings(), "push button")
    dialog = editor("添加服务商")
    if args.probe_save:
        # 改前的输入框没有辅助名称，以原有默认回环地址区分两个明文框。
        entries = [w for w in walk(dialog) if visible(w) and w.getRoleName() == "text"
                   and w.getState().contains(pyatspi.STATE_EDITABLE)]
        assert len(entries) == 2
        address = next(w for w in entries if w.queryText().getText(0, -1) == "http://127.0.0.1:8080/v1")
        name = next(w for w in entries if w != address)
        name.queryEditableText().setTextContents("Loopback fixture")
        address.queryEditableText().setTextContents("http://127.0.0.1:%d/v1" % catalog.server_port)
        click("保存", dialog)
        wait("服务商持久化", lambda: registry.snapshot()["providers"])
        wait("保存后自动读取服务商目录", lambda: catalog.requests)
        assert catalog.requests == 1 and not catalog.unexpected
        print("PASS 服务商保存启动一次目录读取", flush=True)
        return
    if layout:
        # 单独打开一次，纯键盘路径不能借助辅助功能重新指定焦点。
        first = node("名称", "text", dialog)
        second = node("连接地址", "text", dialog)
        wait("首次弹窗名称聚焦", lambda: first.getState().contains(pyatspi.STATE_FOCUSED))
        original = second.queryText().getText(0, -1)
        assert original == "http://127.0.0.1:8080/v1"
        x11("key", "q", "a", "2", "0")
        wait("纯键盘名称输入", lambda: first.queryText().getText(0, -1) == "qa20")
        print("焦点轨迹 直接键入后按一次 Tab", flush=True)
        x11("key", "Tab")
        wait("纯键盘 Tab 聚焦地址", lambda: second.getState().contains(pyatspi.STATE_FOCUSED))
        assert second.queryText().getText(0, -1) == original
        x11("key", "shift+Tab")
        wait("Shift+Tab 返回名称", lambda: first.getState().contains(pyatspi.STATE_FOCUSED))
        assert first.queryText().getText(0, -1) == "qa20"
        x11("key", "Escape")
        wait("纯键盘取消服务商", lambda: not any(w.name == "添加服务商" and visible(w) for w in app))
        assert registry.snapshot()["providers"] == [] and not catalog.requests
        print("PASS 纯键盘直接输入、Tab 到地址、Shift+Tab 返回名称", flush=True)
        click("添加服务商", settings(), "push button")
        dialog = editor("添加服务商")
        name = node("名称", "text", dialog)
        wait("打开时名称自动获得焦点", lambda: name.getState().contains(pyatspi.STATE_FOCUSED))
        assert not match("API 密钥", "password text", dialog)
        notice = node("此连接不发送密钥。需要密钥时请更改认证方式。", "label", dialog)
        capture(dialog, "02-provider", name, notice, node("保存", root=dialog), node("取消", root=dialog))
        assert dialog.queryComponent().getExtents(pyatspi.DESKTOP_COORDS).height < 480
        # 不预先指定焦点，实际键入名称，防止第一个字符覆盖默认地址。
        address = node("连接地址", "text", dialog)
        original = address.queryText().getText(0, -1)
        x11("key", "q", "a", "2", "0")
        wait("首个输入进入名称", lambda: name.queryText().getText(0, -1) == "qa20")
        assert address.queryText().getText(0, -1) == original
        print("焦点轨迹 辅助功能重复聚焦后按一次 Tab", flush=True)
        assert name.queryComponent().grabFocus()
        x11("key", "Tab")
        wait("Tab 聚焦地址", lambda: node("连接地址", "text", dialog).getState().contains(pyatspi.STATE_FOCUSED))
        capture(dialog, "02-provider-tab", name, node("保存", root=dialog), node("取消", root=dialog))
        fill("名称", "Discarded provider", dialog)
        x11("key", "Escape")
        wait("Esc 取消服务商", lambda: not any(w.name == "添加服务商" and visible(w) for w in app))
        assert registry.snapshot()["providers"] == [] and not catalog.requests
        click("添加服务商", settings(), "push button")
        dialog = editor("添加服务商")
        assert node("名称", "text", dialog).queryText().getText(0, -1) == ""
        wait("重开时名称自动获得焦点", lambda: node("名称", "text", dialog).getState().contains(pyatspi.STATE_FOCUSED))
        print("PASS 服务商 Tab、Esc 取消和重开，未保存也未连接", flush=True)
    click("保存", dialog)
    node("请填写服务商名称。", "label", dialog)
    capture(dialog, "03-invalid-name")
    assert registry.snapshot()["providers"] == []
    fill("名称", "Loopback fixture", dialog)
    fill("连接地址", "http://127.0.0.1:%d/v1" % catalog.server_port, dialog)
    short_editor(dialog, "03-provider-short")
    click("保存", dialog)
    expect_page(1)
    node("已连接服务商，读取到 23 个模型。", "label")
    assert catalog.requests == 1 and not catalog.unexpected
    assert registry.snapshot()["models"] == []
    provider, = registry.snapshot()["providers"]
    assert provider["authentication"] == "none" and not provider.get("credentialID")
    assert not provider.get("credentialRevision") and not provider.get("keyEnvironment")
    assert not match("Fixture 10", "check box")
    if layout:
        # 不预先聚焦或滚动，首屏必须看到整页十项和保存入口。
        controls = [node("Fixture %02d" % i, "check box", settings()) for i in range(10)]
        capture(settings(), "04-model-catalog", *controls, node("保存选择", "push button", settings()))
        print("PASS 免密说明和名称首焦，矮窗保存，未滚动看到十项和保存选择", flush=True)
    print("PASS 保存自动读取目录一次，未自动启用模型或调用生成", flush=True)

    click("Fixture 00", role="check box")
    click("下一页", settings())
    expect_page(2)
    node("Fixture 10", "check box")
    click("下一页", settings())
    expect_page(3)
    click("Fixture 22", role="check box")
    assert not node("下一页", "push button", settings()).getState().contains(pyatspi.STATE_SENSITIVE)
    fill("搜索模型", "wire-00", settings())
    assert selected("Fixture 00")
    assert not match("Fixture 22", "check box")
    fill("搜索模型", "not-here", settings())
    node("没有匹配的模型。请换个名称或 ID。", "label")
    fill("搜索模型", "", settings())
    expect_page(1)
    assert selected("Fixture 00")
    click("保存选择", settings())
    node("已保存。取消勾选只隐藏快捷入口，已有聊天保留。", "label")
    before = registry.snapshot()
    assert [m["model"] for m in before["models"]] == ["WIRE-00", "WIRE-22"]
    assert all(m["chatVisible"] for m in before["models"])
    print("PASS 跨页勾选、按 ID 搜索、空结果、清空筛选及持久化", flush=True)

    def edit(name):
        check = node(name, "check box")
        click("参数…", check.parent)
        return editor("编辑模型")

    dialog = edit("Fixture 22")
    assert node("显示名称", "text", dialog).queryText().getText(0, -1) == "Fixture 22"
    if layout:
        wait("编辑时显示名称自动获得焦点",
             lambda: node("显示名称", "text", dialog).getState().contains(pyatspi.STATE_FOCUSED))
    capture(dialog, "05-model", node("保存", root=dialog), node("取消", root=dialog))
    fill("显示名称", "Discarded", dialog)
    click("取消", dialog)
    wait("取消编辑", lambda: not any(w.name == "编辑模型" and visible(w) for w in app))
    assert registry.snapshot() == before
    dialog = edit("Fixture 22")
    assert node("显示名称", "text", dialog).queryText().getText(0, -1) == "Fixture 22"
    fill("显示名称", "Edited local label", dialog)
    short_editor(dialog, "05-model-short")
    click("保存", dialog)
    node("Edited local label", "check box")
    after = registry.snapshot()
    assert after["models"] == [before["models"][0], dict(before["models"][1], name="Edited local label")]
    assert after["providers"] == before["providers"] and catalog.requests == 1
    print("PASS 独立编辑和取消，改名仅更改目标模型名称", flush=True)

    click("在此服务商下手动添加模型…", settings())
    dialog = editor("添加模型")
    fill("显示名称", "Manual fixture", dialog)
    fill("模型 ID", "WIRE-03", dialog)
    click("保存", dialog)
    node("已连接服务商，目录中已找到该模型。", "label")
    assert catalog.requests == 2 and len(registry.snapshot()["models"]) == 3
    before = registry.snapshot()
    for status, text in [
        (401, "服务商拒绝了认证。请检查认证方式或密钥，原配置和选择已保留。"),
        (429, "服务商暂时限流。请稍后刷新，原配置和选择已保留。"),
        (503, "服务商暂时不可用。请稍后刷新，原配置和选择已保留。"),
    ]:
        catalog.status = status
        click("刷新模型列表", settings())
        node(text, "label")
        if status == 401:
            capture(settings(), "06-auth-error")
        assert registry.snapshot() == before and selected("Manual fixture")
    catalog.status = 200
    click("刷新模型列表", settings())
    node("已连接服务商，读取到 23 个模型。", "label")
    assert catalog.requests == 6 and not catalog.unexpected
    assert registry.snapshot() == before
    print("PASS 直接添加后匹配目录，401、429、503 与恢复保持原选择和配置", flush=True)

    for status, text in [
        (403, "当前账号无权读取模型目录。原配置和选择已保留，也可手动添加模型。"),
        (0, "无法读取模型列表，原选择保留。请重试或手动添加模型。"),
    ]:
        count = catalog.requests
        catalog.status = status
        click("刷新模型列表", settings())
        node(text, "label")
        assert catalog.requests > count and registry.snapshot() == before and selected("Manual fixture")
        if not status:
            capture(settings(), "06-disconnected")
    catalog.status = 200
    click("刷新模型列表", settings())
    node("已连接服务商，读取到 23 个模型。", "label")
    assert registry.snapshot() == before and not catalog.unexpected
    print("PASS 目录无权限和传输中断分别提示，重试后原配置不变", flush=True)

    if layout:
        x11("key", "alt+F4")
        wait("关闭设置窗口", lambda: not match("Dunlin Copilot 设置", "frame"))
    click("新聊天")
    click("切换模型…")
    models = node("模型", "list box")
    assert models.querySelection().selectChild(1)
    effort = node("思考强度", "list box")
    assert effort.querySelection().selectChild(3)
    if layout:
        capture(main, "07-picker", node("使用模型", "push button"), node("管理模型…", "push button"))
    click("使用模型")
    node("确认切换", "push button")
    if layout:
        preview = next(w for w in app if match("确认切换", "push button", w))
        capture(preview, "08-switch", node("确认切换", root=preview), node("取消", root=preview))
    assert registry.snapshot() == before
    click("取消")
    wait("关闭切换预览", lambda: not match("确认切换", "push button"))
    assert registry.snapshot() == before and not catalog.unexpected
    print("PASS 跨模型切换及思考强度取消不写配置，无生成或工具请求", flush=True)

    if layout:
        click("切换模型…")
        search = node("查找聊天模型", "text")
        assert search.queryComponent().grabFocus()
        fill("查找聊天模型", "wire-22")
        wait("隐藏的模型不可提交", lambda: not node("使用模型", "push button").getState().contains(pyatspi.STATE_SENSITIVE))
        x11("key", "Return")
        wait("回车移动到匹配项", lambda: any(w.getState().contains(pyatspi.STATE_FOCUSED)
                                           for w in walk(node("模型", "list box"))))
        x11("key", "Escape")
        wait("关闭聊天模型选择器", lambda: not match("使用模型", "push button"))
        assert registry.snapshot() == before
        click("设置…")
        click("服务商", settings(), "toggle button")
        click("添加服务商", settings(), "push button")
        dialog = editor("添加服务商")
        fill("名称", "Invalid endpoint", dialog)
        fill("连接地址", "ftp://127.0.0.1:9/v1", dialog)
        assert node("连接地址", "text", dialog).queryComponent().grabFocus()
        count = catalog.requests
        x11("key", "Return")
        node("请检查服务商名称、API 地址和认证方式。地址应包含 http:// 或 https://。", "label", dialog)
        capture(dialog, "09-invalid-address")
        x11("key", "Escape")
        wait("退出无效连接编辑", lambda: not any(w.name == "添加服务商" and visible(w) for w in app))
        assert registry.snapshot() == before and catalog.requests == count and not catalog.unexpected
        print("PASS 搜索结果键盘定位与取消，回车校验无效地址，不提交也不连接", flush=True)

    if args.chat:
        click("新聊天")

        def composer():
            return next((w for w in walk(main) if visible(w) and w.getRoleName() == "text"
                         and w.getState().contains(pyatspi.STATE_EDITABLE)
                         and w.getState().contains(pyatspi.STATE_SENSITIVE)), None)

        draft = wait("可编辑聊天输入框", composer)
        assert draft.queryEditableText().setTextContents(PROMPT)
        click("切换模型…")
        assert node("模型", "list box").querySelection().selectChild(1)
        assert node("思考强度", "list box").querySelection().selectChild(3)
        click("使用模型")
        node("确认切换", "push button")
        assert registry.snapshot() == before and not catalog.unexpected
        click("确认切换")
        wait("切换模型后保留原草稿", lambda: composer() and composer().queryText().getText(0, -1) == PROMPT)
        saved = registry.snapshot()
        assert saved["revision"] == before["revision"] + 1
        assert saved["providers"] == before["providers"]
        assert saved["models"] == [before["models"][0], dict(before["models"][1], reasoningEffort="high"),
                                    before["models"][2]]
        assert not catalog.unexpected and not catalog.replies
        def context_window():
            for w in app:
                if w.name == "上下文占用" and visible(w):
                    return w
            return None
        def context_text():
            context=wait("上下文占用信息窗", context_window)
            texts=[w.queryText().getText(0,-1) for w in walk(context) if w.getRoleName()=="text"]
            return context,"\n".join(texts)
        catalog.chat_enabled = True
        click("上下文占用")
        context,before_usage=context_text()
        assert "当前占用（最近一次请求输入）：尚无请求用量" in before_usage, before_usage
        click("关闭", context, "push button")
        wait("关闭无用量信息窗", lambda: not context_window())
        click("发送", main, "push button")
        wait("收到指定模型回复", lambda: any(visible(w) and ANSWER in (w.name or "") for w in walk(main)))
        wait("恢复输入", composer)
        assert catalog.replies == 1 and not catalog.unexpected
        capture(main, "10-reply")
        click("上下文占用")
        context,joined=context_text()
        for needle in ("当前窗口：","当前占用（最近一次请求输入）：1.2k tokens","占比：","剩余：",
                       "输出预留：","协议预留：","可用输入预算：","用量来自服务商最近一次请求统计"):
            assert needle in joined, (needle, joined)
        if layout:
            capture(context, "11-context-info")
        click("关闭", context, "push button")
        wait("关闭上下文信息窗", lambda: not context_window())
        print("PASS 确认一次切换目标模型与思考强度，保留草稿，明确发送后回环收发一次；上下文信息窗显示主回合用量与窗口预算", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("library", type=Path)
    parser.add_argument("--direct-settings", action="store_true",
                        help="直接打开设置，独立验证服务商表单")
    parser.add_argument("--probe-save", action="store_true",
                        help="兼容改前未命名输入框，仅验证保存后的模型目录请求")
    parser.add_argument("--layout-dir", type=Path, help="在独占 Xvfb 中检查窄窗口、键盘交互并保存窗口截图")
    parser.add_argument("--atspi-only", action="store_true", help="只通过辅助功能动作打开模态窗口，排查 D-Bus 和窗口树问题")
    parser.add_argument("--chat", action="store_true", help="确认切换后向专用回环夹具发送一次测试草稿")
    args = parser.parse_args()
    if os.environ.get("GDK_BACKEND") not in ("x11", "wayland") or not os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        parser.error("请在独立 D-Bus 和 X11 或 Wayland 会话内运行")
    if args.layout_dir:
        if os.environ["GDK_BACKEND"] != "x11":
            parser.error("窗口截图与键盘检查需要独占 Xvfb")
        args.layout_dir.mkdir(mode=0o700, parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(prefix="gtk-model-settings-") as home:
        directory = Path(home)
        data = directory / "state"
        registry = Registry(args.library, data)
        env = dict(os.environ, HOME=home, XDG_CONFIG_HOME=home + "/config", XDG_CACHE_HOME=home + "/cache",
                   XDG_DATA_HOME=home + "/data", LC_ALL="C.UTF-8", NO_AT_BRIDGE="0", GTK_MODULES="gail:atk-bridge",
                   NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        with Catalog(("127.0.0.1", 0), Handler) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            process = subprocess.Popen([str(args.executable.resolve()), "--data-dir", str(data)], env=env)
            try:
                def application():
                    for app in pyatspi.Registry.getDesktop(0):
                        if hasattr(app, "get_process_id") and app.get_process_id() != process.pid:
                            continue
                        if any(w.name == "Dunlin Copilot" and visible(w) for w in app):
                            return app
                    return None
                app = wait_for(application, process, "Dunlin Copilot")
                exercise(app, process, server, registry, args)
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                server.shutdown()


if __name__ == "__main__":
    main()
