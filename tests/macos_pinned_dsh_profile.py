"""只在 build/ 下创建新的 Copilot 验收资料。绝不打开既有资料目录。"""
import ctypes as C
import os
from pathlib import Path
import shutil
import sys

from cli_desktop_plugins import call, owner, sdk
from macos_pinned_dsh_install import check_package, pins


def verify_originals(assets, archives, originals):
    node = Path(shutil.which("node")).resolve(strict=True)
    assert node.name == "node" and assets.is_dir()
    # 核对所有固定包后再执行已选择的本地插件。这里不加载模型或保存凭据。
    prepared = []
    for pin in pins():
        path = originals / (pin["name"] + "-" + pin["version"])
        check_package(pin, archives, path)
        prepared.append((pin["name"], path))
    return node, prepared


def bind_originals(db, home, assets, node, prepared):
    configs = {"dsh-project-manager": dict(projectSessionMode="inherit", landfill=False),
               "dsh-checkpoint-rewind": dict(provider="copy", snapshotDir=str(home / "snapshots"))}
    call(db, "extensions.assets", path=str(assets))
    assert call(db, "compat.detect", node=str(node))["action"] == "reuse"
    assert call(db, "compat.enable", node=str(node))["healthy"]
    for name, path in prepared:
        rows = call(db, "extensions.import", path=str(path))
        row, = [item for item in rows if item["package"] == name]
        assert not row["enabled"]
        who = {key: row[key] for key in ("source", "package", "version")}
        rows = call(db, "extensions.bind", **who, enabled=True,
                    acceptHostPermissions=True, config=configs.get(name, {}))
        assert any(item["package"] == name and item["active"] for item in rows)
        print("PASS imported and enabled", name, row["version"])
    clients = call(db, "extensions.clients")
    assert len(clients) == 6 and len(call(db, "extensions.themes")) == 4
    assert call(db, "extensions.quiesce")["closed"] == 6


def prepare(home, assets, archives, originals):
    node, prepared = verify_originals(assets, archives, originals)
    build = Path(__file__).resolve().parents[1] / "build"
    assert home.is_relative_to(build.resolve()) and home != build.resolve()
    home.mkdir(mode=0o700)
    for key in ["HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
        os.environ[key] = str(home)
    state, work = home / "state", home / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    (work / "owned-note.txt").write_text("DSH acceptance only\n")
    with owner(state) as db:
        assert sdk.dc_bind_identity(db, b"local")
        assert sdk.dc_add_chat(db, b"owned", "DSH 六包验收".encode(), os.fsencode(work))
        bind_originals(db, home, assets, node, prepared)
    with owner(state) as db:
        call(db, "extensions.assets", path=str(assets))
        report = call(db, "extensions.restore")
        assert report["restored"] == 6 and not report["failed"], report
        clients = call(db, "extensions.clients")
        assert len(clients) == 6 and {item["package"] for item in clients} == {n for n, _ in prepared}
        assert len(call(db, "extensions.themes")) == 4 and not call(db, "extensions.faults")
        print("PASS cold restore", report)
        assert call(db, "extensions.quiesce")["closed"] == 6
    print("Ready for Copilot --data-dir", state)


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("仅可在 macOS 上启用断言运行")
    os.umask(0o077)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    cli, library, assets, archives, originals = [Path(v).resolve(strict=True) for v in sys.argv[1:6]]
    prepare(Path(sys.argv[6]).resolve(), assets, archives, originals)
