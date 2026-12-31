"""用空插件库启动签名 Copilot。实际目录选择、启用、调用、禁用和卸载都通过本次窗口。"""
import ctypes as C
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from macos_owned_gui import window
from macos_pinned_dsh_gui import SELECT, PAGES, actions, audit, populate
from macos_pinned_dsh_profile import call, owner, sdk, pins, verify_originals


def exercise():
    cli, lib, app, ax, archives, originals, root, output, picker = (Path(v).resolve() for v in sys.argv[1:])
    assets = app.parents[1] / "Resources" / "ExtensionAssets"
    node, packages = verify_originals(assets, archives, originals)
    assert len(packages) == 6 and {q[0] for q in packages} == set(SELECT)
    versions = {pin["name"]: pin["version"] + "+dunlin.3" for pin in pins()}
    assert root.parent == Path("build/mac-live").resolve(strict=True) and not root.exists()
    assert output.parent == Path("reports/mac-live-20261226/gui").resolve(strict=True)
    for path in (cli, lib, app, ax, picker):
        print("ARTIFACT", hashlib.sha256(path.read_bytes()).hexdigest(), path)
    root.mkdir(mode=0o700)
    output.mkdir(mode=0o700)
    for key in ["HOME", "CFFIXED_USER_HOME", "TMPDIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
        os.environ[key] = str(root)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    (work / "owned-note.txt").write_text("DSH acceptance only\n")
    with owner(state) as db:
        assert sdk.dc_bind_identity(db, b"local")
        assert sdk.dc_add_chat(db, b"owned", "DSH 六包验收".encode(), os.fsencode(work))
        call(db, "extensions.assets", path=str(assets))
        assert call(db,"compat.detect",node=str(node))["action"] == "reuse"
        assert call(db,"compat.enable",node=str(node))["healthy"]
        assert call(db,"extensions.list") == []
    print("EMPTY no imports, no bindings")
    with window(app, ax, root, output/"1") as (run, expect, process):
        expect("chat.row.owned","settings.open")
        run("front")
        assert run("press","chat.row.owned") == "0"
        assert run("press","settings.open") == "0"
        expect("com_apple_SwiftUI_Settings_window","DSH 兼容环境")
        assert run("press","插件") == "0"
        expect("添加插件","本地库还没有插件",absent=("plugin.enabled.dsh",))
        for name, directory in packages:
            run("front")
            time.sleep(.3)
            print("SELECT", name, directory)
            # 选择器只记录本轮固定目录，不能把系统侧边栏或最近位置写进验收日志。
            subprocess.run([picker,str(process.pid),directory],check=True,timeout=38)
            toggle = "plugin.enabled." + name
            view = expect(toggle,absent=("本地库还没有插件",))
            assert re.search(re.escape(toggle)+r" .* 0\s*\n",view)
            assert "plugin.tools."+name not in view and "plugin.page."+name not in view
            print("PASS imported disabled", name)
        # 只对刚从固定原包核验过的名称和版本启用，测试资料未配置任何模型。
        assert verify_originals(assets,archives,originals) == (node,packages)
        for name, directory in packages:
            toggle = "plugin.enabled." + name
            assert run("press",toggle) == "0"
            expect("启用插件？","信任并启用",name + " · " + versions[name])
            assert run("press","信任并启用") == "0"
            view = expect("plugin.tools."+name,*([] if name not in PAGES else ["plugin.page."+name]),
                          absent=("信任并启用",),limit=60)
            assert re.search(re.escape(toggle)+r" .* 1\s*\n",view)
            print("PASS enabled", name)
    # 首次启用没有预设内容。使用原包的 HTTP 服务写入三组有辨识度的内容，
    # 后续窗口从磁盘重开，仍用原验收的非空值、位置和实例数量断言。
    populate(root,assets)
    with window(app,ax,root,output/"commands") as (run,expect,process):
        activate,invoke,cycle,_,_ = actions(run,expect,root)
        activate()
        for name in SELECT:
            invoke(name)
            cycle(name,versions[name])
    audit(root,1)
    with window(app,ax,root,output/"2") as (run,expect,process):
        activate,invoke,_,_,uninstall = actions(run,expect,root)
        activate()
        for name in SELECT:
            invoke(name)
        for name in SELECT:
            uninstall(name)
    audit(root,2)
    with window(app,ax,root,output/"3") as (run,expect,process):
        expect("chat.row.owned","settings.open")
        assert run("press","settings.open") == "0"
        expect("DSH 兼容环境")
        assert run("press","插件") == "0"
        expect("本地库还没有插件",absent=("plugin.page.dsh","plugin.enabled.dsh"))
    with owner(state) as db:
        assert not call(db,"extensions.list") and not call(db,"extensions.faults")
    assert (work / "owned-note.txt").read_text() == "DSH acceptance only\n"
    print("PASS picker 6/6, 12/12 command receipts, 4 launches, no plugins after cold reopen")


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__ or len(sys.argv) != 10:
        raise SystemExit("需要 macOS、产品及独立资料路径")
    os.umask(0o077)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p,C.c_char_p], C.c_int
    exercise()
