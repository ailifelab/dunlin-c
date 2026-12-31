"""用生产安装器取得带客户端的六个固定包，导出前逐文件核对归档。"""
from contextlib import closing
import base64
import ctypes as C
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import sys
import tarfile
import tempfile

from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire


def pins():
    values = json.loads(Path("catalogs/dsh-test-pins.json").read_text())
    assert len(values) == len({v["name"] for v in values}) == 6
    return values


def check_package(pin, archives, tree):
    """除 C 安装器补写的清单外，所有文件都应与固定 tarball 内容相同。"""
    name, version = pin["name"], pin["version"]
    bundle = archives / f"{name}-{version}.tgz"
    content = bundle.read_bytes()
    assert hashlib.sha256(content).hexdigest() == pin["archiveSHA256"]
    assert "sha512-" + base64.b64encode(hashlib.sha512(content).digest()).decode() == pin["integrity"]
    files = set()
    with tarfile.open(bundle, "r:gz") as tar:
        for member in tar:
            entry = PurePosixPath(member.name)
            assert entry.parts[0] == "package" and ".." not in entry.parts
            if member.isdir():
                continue
            path = tree.joinpath(*entry.parts[1:])
            assert member.isfile() and path not in files and path.resolve().is_relative_to(tree)
            assert path.read_bytes() == tar.extractfile(member).read(), member.name
            files.add(path)
    manifest = tree / "dunlin.json"
    assert manifest not in files
    actual = list(tree.rglob("*"))
    assert not any(p.is_symlink() for p in actual)
    assert {p for p in actual if p.is_file()} == files | {manifest}
    package = json.loads((tree / "package.json").read_bytes())
    wrapper = json.loads(manifest.read_bytes())
    assert package["name"] == wrapper["packageId"] == name
    assert package["version"] == wrapper["upstreamVersion"] == version
    assert wrapper["adapterRevision"] == 3 and wrapper["version"] == version + "+dunlin.3"
    assert wrapper["entry"] == package["main"].removeprefix("./")
    assert tree / wrapper["entry"] in files and tree / wrapper["client"]["entry"] in files
    slot = "settings.general.item" if name == "dsh-catppuccin" else "dunlin.workbench"
    assert wrapper["client"]["slots"] == [slot]
    return dict(name=name, version=version, files=len(files), slot=slot, entry=wrapper["entry"],
                client=wrapper["client"]["entry"], manifest=hashlib.sha256(manifest.read_bytes()).hexdigest())


def install(library, assets, archives, output):
    sdk = SDK(library)
    for fn in [sdk.lib.dc_catalog_call, sdk.lib.dc_extensions_call]:
        fn.argtypes = [C.c_void_p, C.c_char_p, C.c_void_p]
        fn.restype = C.c_void_p
    output.mkdir(mode=0o700)
    with tempfile.TemporaryDirectory(prefix="dsh-install-") as tmp:
        root = Path(tmp).resolve()
        data = root / "state"
        data.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(data))
        assert db

        def call(op, **fields):
            fn = sdk.lib.dc_catalog_call if op.startswith("catalog.") else sdk.lib.dc_extensions_call
            result = sdk.take(fn(db, wire(dict(op=op, **fields)), None))
            assert result["ok"], (op, result.get("error"))
            return result["data"]

        try:
            call("extensions.assets", path=str(assets))
            node = str(Path(shutil.which("node")).resolve(strict=True))
            assert call("compat.enable", node=node)["healthy"]
            refs = []
            for pin in pins():
                name, version = pin["name"], pin["version"]
                print("START", name, version, flush=True)
                rows = call("catalog.npm.install", repository="https://github.com/" + pin["repository"],
                            version=version)
                row, = (p for p in rows if p["package"] == name)
                assert not row["enabled"] and not row["active"]
                assert row["source"] == "npm:" + name and row["version"] == version + "+dunlin.3"
                with closing(isolated_sqlite.connect(data / "conversations.sqlite")) as sql:
                    path, digest = sql.execute("SELECT path,digest FROM extension_versions WHERE package=?",
                                               (name,)).fetchone()
                    assert sql.execute("SELECT count(*) FROM extension_calls").fetchone() == (0,)
                store = Path(path).resolve(strict=True)
                assert store.is_relative_to(data / "extension-store")
                receipt = check_package(pin, archives, store)
                target = output / f"{name}-{version}"
                shutil.copytree(store, target)
                # 临时导出仅供下一轮隔离导入。验证后不能调整原始文件内容。
                for directory in [target, *(p for p in target.rglob("*") if p.is_dir())]:
                    directory.chmod(0o700)
                assert check_package(pin, archives, target) == receipt
                print("PASS", json.dumps(dict(receipt, digest=digest)), flush=True)
                refs.append((row["source"], name, store))
            # 卸载本身需要写审计，放在六次安装无派发的断言之后。
            for source, name, store in refs:
                remaining = call("extensions.uninstall", source=source, package=name)
                assert all(p["package"] != name for p in remaining)
                assert not store.exists()
            assert call("extensions.list") == []
        finally:
            sdk.lib.dc_close(db)


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    library, assets, archives, output = [Path(v).resolve() for v in sys.argv[1:]]
    assert output.is_relative_to(Path("build").resolve()) and not output.exists()
    install(library, assets, archives, output)
