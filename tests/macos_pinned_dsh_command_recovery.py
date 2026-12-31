"""真实 Command 控制终端调用。只移动本次复制到临时目录的 Node。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

from cli_desktop_plugin_actions import receipts, terminal
from cli_desktop_plugins import bound, confirm, owner, run, sdk
from desktop_compatibility_engine import engine_copy
from macos_pinned_dsh_cli import audit, receipt_data, seed_and_check
from macos_pinned_dsh_install import check_package, pins
from macos_pinned_dsh_node import isolated


def exercise(home, node, tree, assets):
    root = isolated(home)
    work = home / "work"
    work.mkdir(mode=0o700)
    with owner(root) as db:
        assert sdk.dc_add_chat(db, b"owned", b"Owned theme recovery", os.fsencode(work))
    binary = engine_copy(node, home / "engine")
    held = binary.with_name("owned-held-node")
    host = ("node-dsh", str(assets), str(binary))
    assert confirm(root, "plugin-compat-detect", *host[1:])["action"] == "reuse"
    assert confirm(root, "plugin-compat-enable", *host[1:])["state"] == "ready"
    item, = confirm(root, "plugin-import", tree, *host)["plugins"]
    ref = bound(item)
    assert ref[1:3] == ("dsh-catppuccin", "0.2.6+dunlin.3")
    assert confirm(root, "plugin-enable", *ref, *host)["activationVerified"]
    seed_and_check(root, ref, assets, work)
    action = "catppuccin_themes"
    menu = ("plugin-commands", *ref, *host)
    invoke = ("plugin-run", *ref, action, "chat", "owned", "show", *host)

    def check_action(cycle):
        entries, _ = terminal(root, menu, ["load"])
        assert action in {item["command"] for item in entries["commands"]}
        result, screen = terminal(root, invoke, ["load", "run"])
        assert result["effectState"] == "reported" and result["shown"]
        shown = screen.split("插件返回（不可信内容） ".encode(), 1)[1].splitlines()[0]
        assert len(shown) == result["resultBytes"]
        assert hashlib.sha256(shown).hexdigest() == result["resultSha256"]
        receipt_data(ref[1], json.loads(shown))
        calls = audit(root, ref, action)
        assert len(calls) == cycle and calls[-1][1:4] == ("reported", result["argumentsSha256"], "owned")
        assert len({c[0] for c in calls}) == len({c[4] for c in calls}) == cycle
        print("PASS Command", cycle, "distinct calls and instances", result["resultSha256"])

    check_action(1)
    before = receipts(root)

    def hold(step, screen, process):
        assert step == 0 and process.poll() is None and os.fsencode(binary) in screen
        binary.rename(held)

    # 人已看到解释器路径但尚未答复时副本移走，复核不能再使用过时审阅。
    reply, _ = terminal(root, invoke, ["load"], code=1, review=hold)
    assert "确认期间已变化" in reply["text"] and receipts(root) == before
    print("PASS executable lost during review, no dispatch")
    for label in ("missing-1", "missing-2", "directory", "non-executable"):
        if label == "directory":
            binary.mkdir(mode=0o700)
        if label == "non-executable":
            binary.write_text("owned inert file")
        for request in (menu, invoke):
            reply, _ = terminal(root, request, [], code=1)
            assert "解释器" in reply["text"]
        assert receipts(root) == before
        assert not run(root, "plugin-faults")["faults"]
        row, = run(root, "plugin-list")["plugins"]
        assert row["enabled"] and bound(row) == ref
        print("PASS", label, "menu and run refused, unchanged binding and receipts")
        if binary.exists():
            binary.rename(binary.with_name("owned-" + label))
    held.rename(binary)
    check_action(2)
    assert not run(root, "plugin-faults")["faults"]
    assert confirm(root, "plugin-remove", *ref[:2])["removed"]
    assert not run(root, "plugin-list")["plugins"]
    assert not confirm(root, "plugin-compat-disable")["enabled"]
    print("PASS same path restored, no duplicate execution, clean removal")


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    cli, library, assets, archives, originals = [Path(v).resolve(strict=True) for v in sys.argv[1:]]
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    tree = originals / "dsh-catppuccin-0.2.6"
    check_package(next(p for p in pins() if p["name"] == "dsh-catppuccin"), archives, tree)
    system_node = Path(shutil.which("node")).resolve(strict=True)
    os.environ["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
    assert shutil.which("node") is None
    with tempfile.TemporaryDirectory(prefix="owned-command-engine-") as tmp:
        exercise(Path(tmp).resolve(), system_node, tree, assets)
