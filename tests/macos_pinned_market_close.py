"""在真实原版市场目录查询运行时关闭页面及应用，核对 C 回执和重启绑定。"""
from contextlib import closing
import ctypes as C
import os
from pathlib import Path
import shutil
import sys
import tempfile
from time import monotonic

from cli_desktop_plugins import call, extension, owner, sdk
from desktop_fixture_sqlite import isolated_sqlite
from desktop_plugin_http import plugin_http
from macos_pinned_dsh_install import check_package, pins


def exercise(root, assets, package, mode):
    for key in ["HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
        os.environ[key] = str(root)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    with owner(state) as db:
        assert sdk.dc_bind_identity(db, b"local")
        assert sdk.dc_add_chat(db, b"owned", b"Market close", os.fsencode(work))
        call(db, "extensions.assets", path=str(assets))
        node = str(Path(shutil.which("node")).resolve(strict=True))
        assert call(db, "compat.detect", node=node)["action"] == "reuse"
        assert call(db, "compat.enable", node=node)["healthy"]
        row, = call(db, "extensions.import", path=str(package))
        who = {field: row[field] for field in ("source", "package", "version")}
        assert who["package"] == "dshmarket" and who["version"] == "1.73.15+dunlin.3"
        call(db, "extensions.bind", **who, enabled=True, acceptHostPermissions=True)
        active, = call(db, "extensions.clients")
        assert active["digest"] == "5582eb368c2145f21471e50d18a0f3d6da9b7c9572c19b5c98cd977bee02627e"
        scope = dict(who, instance=active["instance"], chat="owned")

        def command(action, fields):
            receipt = call(db, "extensions.command", **scope, command=action,
                           arguments=dict(fields, _surface="catalog-one"))
            assert receipt["ok"] and receipt["effectState"] == "reported"
            return receipt["data"]

        catalog = plugin_http(command, "/dsh-market/registry", "GET", None)["body"]["registry"]
        names = list(dict.fromkeys(p["npm"] for p in catalog["plugins"] if p.get("npm")))
        print("START", mode, "public registry", len(catalog["plugins"]), "npm names", len(names))
        assert len(names) >= 128
        handles = []
        # 首屏和后台扫描使用同一个页面的两次原版并发调用，不改变插件及网络设置。
        for start, count in [(0, 24), (24, 64)]:
            result = command("http", dict(method="POST", url="/dsh-market/discovery-compatibility",
                                           body=dict(packages=names[start:start + count]), acceptGzip=True))
            if "pendingHandle" in result:
                handles.append(result["pendingHandle"])
            else:
                assert result["status"] == 200 and len(result["body"]["plugins"]) == count
        assert handles, "没有在飞批次，未覆盖关闭时序"
        with closing(isolated_sqlite.connect(state / "conversations.sqlite")) as sql:
            def check():
                return [sql.execute("SELECT c.status,r.state FROM extension_requests r JOIN extension_calls c "
                                    "ON c.id=r.call WHERE r.id=?", (handle,)).fetchone() for handle in handles]
            assert check() == [("running", "running")] * len(handles)
            started = monotonic()
            if mode == "close":
                reply = extension(db, "extensions.command", **scope, command="ui.close",
                                  arguments={"_surface": "catalog-one"})
            else:
                reply = extension(db, "extensions.quiesce")
            rows = check()
            errors = sql.execute("SELECT package,phase,error,isolation_result FROM extension_faults").fetchall()
            print("DRAIN", mode, round(monotonic() - started, 3), "s", reply["ok"], rows, errors)
            assert reply["ok"] and not errors and rows == [("reported", "reported")] * len(handles)
            assert not sql.execute("SELECT count(*) FROM extension_calls WHERE status='running'").fetchone()[0]
        if mode == "close":
            assert call(db, "extensions.quiesce")["closed"] == 1
        else:
            assert reply["data"]["closed"] == 1
    with owner(state) as db:
        call(db, "extensions.assets", path=str(assets))
        report = call(db, "extensions.restore")
        assert report["restored"] == 1 and not report["failed"] and not call(db, "extensions.faults")
        restored, = call(db, "extensions.clients")
        assert restored["instance"] != active["instance"] and restored["digest"] == active["digest"]
        with closing(isolated_sqlite.connect(state / "conversations.sqlite")) as sql:
            assert sql.execute("SELECT count(*) FROM extension_calls WHERE method='http'").fetchone() == (3,)
        assert call(db, "extensions.quiesce")["closed"] == 1
        print("PASS", mode, "cold restore without quarantine or replay")


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    cli, library, assets, archives, originals = [Path(v).resolve(strict=True) for v in sys.argv[1:6]]
    package = originals / "dshmarket-1.73.15"
    check_package(next(p for p in pins() if p["name"] == "dshmarket"), archives, package)
    for mode in ["close", "quiesce"]:
        with tempfile.TemporaryDirectory(prefix="owned-market-") as tmp:
            exercise(Path(tmp).resolve(), assets, package, mode)
