"""用原版插件检验 macOS 上可选 Node 丢失、路径错误和原路径恢复。"""
from contextlib import closing
import ctypes as C
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from cli_desktop_plugins import call, confirm, extension, owner, run, sdk
from desktop_compatibility_engine import engine_copy
from desktop_fixture_sqlite import isolated_sqlite
from macos_pinned_dsh_install import check_package, pins


def isolated(home):
    for key in ["HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
        os.environ[key] = str(home)
    root = home / "state"
    root.mkdir(mode=0o700)
    with owner(root) as db:
        assert sdk.dc_bind_identity(db, b"local")
    return root


def wrong(assets, home):
    root = isolated(home)
    missing = home / "missing" / "node"
    directory = home / "folder" / "node"
    directory.mkdir(parents=True)
    inert = home / "node"
    inert.write_text("not executable")
    for path in [missing, directory, inert]:
        for command in ["plugin-compat-detect", "plugin-compat-enable"]:
            confirm(root, command, assets, path, code=1)
    assert not run(root, "plugin-compat-status")["enabled"]
    print("PASS Command refuses missing, directory and non-executable Node")
    mismatches = []
    with owner(root) as db:
        call(db, "extensions.assets", path=str(assets))
        for label, path in [("missing", missing), ("directory", directory), ("non-executable", inert)]:
            for op in ["compat.detect", "compat.enable"]:
                result = extension(db, op, node=str(path))
                state = call(db, "compat.status")
                observed = result.get("error") or result.get("data", {}).get("action")
                print(label, op, observed, state["state"])
                if result["ok"] or observed != "node_unavailable" or state["state"] != "faulted":
                    mismatches.append([label, op, observed])
                assert not state["enabled"] and not state["healthy"]
        assert not mismatches, mismatches
        # 保留可执行但不满足协议的既有不兼容路径，绝不确认下载或替换。
        assert call(db, "compat.detect", node="/usr/bin/false")["action"] == "outdated"
        reply = extension(db, "compat.enable", node="/usr/bin/false")
        assert not reply["ok"] and reply["error"] == "engine_upgrade_confirmation_required"
        assert not call(db, "compat.status")["enabled"] and not call(db, "extensions.list")
    assert not list((root / "Compatibility").rglob("node"))
    print("PASS no download, host activation or plugin installation on invalid selection")


def recover(assets, home, originals, archives, system_node):
    root = isolated(home)
    pin, = [p for p in pins() if p["name"] == "dsh-catppuccin"]
    tree = originals / (pin["name"] + "-" + pin["version"])
    check_package(pin, archives, tree)
    node = engine_copy(system_node, home / "runtime")
    with owner(root) as db:
        call(db, "extensions.assets", path=str(assets))
        assert call(db, "compat.detect", node=str(node))["action"] == "reuse"
        assert call(db, "compat.enable", node=str(node))["healthy"]
        row, = call(db, "extensions.import", path=str(tree))
        who = {key: row[key] for key in ("source", "package", "version")}
        active, = call(db, "extensions.bind", **who, enabled=True, acceptHostPermissions=True)
        assert active["active"] and len(call(db, "extensions.themes")) == 4
        assert call(db, "extensions.quiesce")["closed"] == 1
    saved = node.rename(node.with_name("held-node"))
    for cycle in [1, 2]:
        with owner(root) as db:
            call(db, "extensions.assets", path=str(assets))
            report = call(db, "extensions.restore")
            print("Cold restore", cycle, report)
            assert not report["restored"] and "dsh_saved_engine_unavailable" in report["errors"]
            assert not call(db, "compat.status")["healthy"] and not call(db, "extensions.clients")
            item, = call(db, "extensions.list")
            assert item["enabled"] and not item["active"] and not item["versions"][0]["quarantined"]
            assert not call(db, "extensions.faults")
        assert len(run(root, "plugin-list")["plugins"]) == 1 and not node.exists()
    saved.rename(node)
    with owner(root) as db:
        call(db, "extensions.assets", path=str(assets))
        report = call(db, "extensions.restore")
        assert report["restored"] == 1 and not report["failed"], report
        assert len(call(db, "extensions.themes")) == 4
        with closing(isolated_sqlite.connect(root / "conversations.sqlite")) as sql:
            # 绑定、停机本身必须留下回执。两次失败重启期间不得额外绑定或派发业务命令。
            calls = sql.execute("SELECT method,status FROM extension_calls ORDER BY rowid").fetchall()
            assert calls == [("plugins.bind", "reported"), ("plugins.quiesce", "reported"),
                             ("plugins.bind", "reported")], calls
        call(db, "extensions.uninstall", source=who["source"], package=who["package"])
        assert call(db, "compat.disable")["state"] == "off"
    print("PASS original theme cold restoration without duplicated plugin actions")


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    cli, library, assets, archives, originals = [Path(v).resolve(strict=True) for v in sys.argv[1:]]
    system_node = Path(shutil.which("node")).resolve(strict=True)
    os.environ["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
    assert shutil.which("node") is None
    for target in [cli, library]:
        linked = subprocess.check_output(["/usr/bin/otool", "-L", target])
        assert b"libnode" not in linked
    with tempfile.TemporaryDirectory(prefix="dsh-core-") as tmp:
        root = isolated(Path(tmp).resolve())
        assert not run(root, "plugin-list")["plugins"] and not run(root, "plugin-compat-status")["enabled"]
        assert not (root / "Compatibility").exists()
        print("PASS core without Node on PATH, no libnode linkage or runtime install")
    with tempfile.TemporaryDirectory(prefix="dsh-cold-") as tmp:
        recover(assets, Path(tmp).resolve(), originals, archives, system_node)
    with tempfile.TemporaryDirectory(prefix="dsh-invalid-") as tmp:
        wrong(assets, Path(tmp).resolve())
