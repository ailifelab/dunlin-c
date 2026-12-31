"""实跑 Command 和原版六包，在不同进程间核对回执与持久状态。"""
from contextlib import closing
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import traceback

from cli_desktop_plugins import bound, call, confirm, encode, owner, run, save, sdk
from cli_desktop_plugin_actions import terminal
from desktop_fixture_sqlite import isolated_sqlite
from desktop_plugin_http import plugin_http
from macos_pinned_dsh_install import pins, check_package


cases = {
    "dsh-better-sidebar": ("sidebar_files", None, b"owned-note.txt"),
    "dsh-catppuccin": ("catppuccin_themes", None, b"catppuccin-mocha"),
    "dsh-image-gen": ("tool:canvas_state", None, b"canvas"),
    "dshmarket": ("market_presets", None, b"Owned preset"),
    "dsh-project-manager": ("project_cards", None, b"Owned card"),
    "dsh-checkpoint-rewind": ("slash:checkpoint", {"input": "list"}, b"success"),
}
routes = {
    "dsh-better-sidebar": "/sidebar/api/fs.tree",
    "dsh-catppuccin": "/catppuccin/state",
    "dshmarket": "/dsh-market/presets",
    "dsh-project-manager": "/_dsh/dsh-project-manager/state",
}


def receipt_data(name, result):
    """回执必须来自对应的原版操作，核对实际值，不能仅靠菜单标题匹配。"""
    if name in routes:
        assert result["ok"] and result["route"] == routes[name]
    if name == "dsh-better-sidebar":
        assert result["entries"] == [{"name": "owned-note.txt", "isDir": False, "isSymlink": False}]
        assert not result["truncated"]
    if name == "dsh-catppuccin":
        assert result["selected"] == "catppuccin-mocha"
        assert {item["name"] for item in result["themes"]} == {
            "catppuccin-" + flavor for flavor in ["latte", "frappe", "macchiato", "mocha"]}
    if name == "dshmarket":
        assert result["presets"] == [{"name": "Owned preset", "bundles": 0, "disabled": 0}]
    if name == "dsh-project-manager":
        assert result["cards"] == [{"title": "Owned card", "group": "Owned group", "status": "调研"}]
    if name == "dsh-image-gen":
        assert not result.get("isError") and result["content"]
    if name == "dsh-checkpoint-rewind":
        assert result["result"]["kind"] == "success" and result["result"]["text"]
    print("RECEIPT", name, result if name in routes else list(result))


def seed_and_check(root, ref, assets, work):
    """加载已启用绑定，在本地权威服务写入可复查的值。只核对手工选择的原版路由。"""
    source, name, version, digest = ref
    who = dict(source=source, package=name, version=version)
    with owner(root) as db:
        call(db, "extensions.assets", path=str(assets))
        restored = call(db, "extensions.restore")
        assert restored["restored"] == 1 and not restored["failed"], restored
        active, = call(db, "extensions.clients")
        assert active["package"] == name and active["digest"] == digest and active["instance"]

        def command(action, args):
            response = call(db, "extensions.command", **who, instance=active["instance"],
                            chat="owned", command=action, arguments=args)
            assert response["ok"] and response["effectState"] == "reported", response.get("effectState")
            return response["data"]

        def route(path, value=None):
            return plugin_http(command, path, "GET" if value is None else "POST", value)["body"]

        if name == "dsh-better-sidebar":
            body = dict(sessionId="owned", path=str(work), name="owned-note.txt")
            assert route("/sidebar/api/fs.createFile", body)["ok"]
            assert (work / body["name"]).is_file()
        if name == "dsh-catppuccin":
            assert len(call(db, "extensions.themes")) == 4
            assert plugin_http(command, "/catppuccin/state", "PUT", {"skin": "catppuccin-mocha"})["body"]["ok"]
        if name == "dshmarket":
            assert route("/dsh-market/presets", dict(action="save", name="Owned preset",
                                                     bundleOrder=[], disabled=[]))["ok"]
        if name == "dsh-project-manager":
            group = route("/_dsh/dsh-project-manager/group/create", {"name": "Owned group"})
            entry = dict(group=group["result"]["id"], title="Owned card")
            assert route("/_dsh/dsh-project-manager/card/create", entry)["ok"]
        assert call(db, "extensions.quiesce")["closed"] == 1


def audit(root, ref, method):
    with owner(root), closing(isolated_sqlite.connect(root / "conversations.sqlite")) as sql:
        return sql.execute("SELECT c.id,c.status,c.args_hash,s.chat,s.instance FROM extension_calls c "
                           "JOIN extension_native_scopes s ON s.call=c.id WHERE c.source=? AND c.package=? "
                           "AND c.version=? AND c.method=? ORDER BY c.rowid", (*ref[:3], method)).fetchall()


def exercise(pin, directory, archives, assets, node):
    name, version = pin["name"], pin["version"]
    path = directory / f"{name}-{version}"
    receipt = check_package(pin, archives, path)
    host = ("node-dsh", str(assets), str(node))
    action, arguments, marker = cases[name]
    with tempfile.TemporaryDirectory(prefix="dsh-command-") as tmp:
        home = Path(tmp).resolve()
        for key in ["HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
            os.environ[key] = str(home)
        root, work = home / "state", home / "work"
        root.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        with owner(root) as db:
            assert sdk.dc_bind_identity(db, b"local")
            assert sdk.dc_add_chat(db, b"owned", b"Owned", os.fsencode(work))
        assert not run(root, "plugin-compat-status")["enabled"]
        assert confirm(root, "plugin-compat-enable", *host[1:])["state"] == "ready"
        row, = confirm(root, "plugin-import", path, *host)["plugins"]
        assert not row["enabled"] and row["package"] == name and row["version"] == version + "+dunlin.3"
        ref = bound(row)
        config = {"dsh-project-manager": dict(projectSessionMode="inherit", landfill=False),
                  "dsh-checkpoint-rewind": dict(provider="copy", snapshotDir=str(home / "snapshots"))}.get(name)
        if config:
            before = run(root, "plugin-config", *ref[:3])["hash"]
            assert save(root, ref[:3], before, encode(config))["hash"] != before
        assert confirm(root, "plugin-enable", *ref, *host)["activationVerified"]
        assert run(root, "plugin-client", *ref)["slots"] == [receipt["slot"]]
        seed_and_check(root, ref, assets, work)
        command = ("plugin-run", *ref, action, "chat", "owned", "show", *host)
        body = encode(arguments) if arguments else None
        for cycle in [1, 2]:
            # 每个 CLI 进程独立装载宿主，回执中的运行实例也必须改变。
            menu, _ = terminal(root, ("plugin-commands", *ref, *host), ["load"])
            public = {row["command"] for row in menu["commands"]}
            assert action in public and "http" not in public, (name, action, sorted(public))
            if cycle == 1:
                terminal(root, command, ["load", "no"], body=body, code=1)
                if not arguments:
                    terminal(root, command, ["load"], body=b'{"url":"/other"}', code=64)
                assert audit(root, ref, action) == []
            reply, screen = terminal(root, command, ["load", "run"], body=body)
            assert reply["effectState"] == "reported" and reply["shown"] and reply["resultBytes"] > 0
            shown = screen.split("插件返回（不可信内容） ".encode(), 1)[1].splitlines()[0]
            assert marker.lower() in shown.lower(), (name, shown[:450])
            assert len(shown) == reply["resultBytes"] and hashlib.sha256(shown).hexdigest() == reply["resultSha256"]
            receipt_data(name, json.loads(shown))
            calls = audit(root, ref, action)
            assert len(calls) == cycle and calls[-1][1:4] == ("reported", reply["argumentsSha256"], "owned")
            assert len({c[0] for c in calls}) == len({c[4] for c in calls}) == cycle
            print("PASS", name, cycle, action, reply["resultSha256"], reply["resultBytes"], flush=True)
            assert not confirm(root, "plugin-disable", *ref[:3])["plugin"]["enabled"]
            run(root, "plugin-client", *ref, code=1)
            terminal(root, command, [], body=body, code=1)
            assert audit(root, ref, action) == calls
            if cycle == 1:
                assert confirm(root, "plugin-enable", *ref, *host)["activationVerified"]
        assert confirm(root, "plugin-remove", *ref[:2])["removed"]
        assert run(root, "plugin-list")["plugins"] == [] and not list((root / "extension-store").iterdir())
        terminal(root, command, [], body=body, code=1)
        assert audit(root, ref, action) == calls
        assert run(root, "plugin-faults")["faults"] == []
        print("PASS uninstall and restart refusal", name, flush=True)


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    cli, library, assets, archives, directory = [Path(v).resolve(strict=True) for v in sys.argv[1:]]
    node = Path(shutil.which("node")).resolve(strict=True)
    for item in [cli, library, assets / "assets.json", node]:
        print("INPUT", item.name, hashlib.sha256(item.read_bytes()).hexdigest(), flush=True)
    failed = []
    for pin in pins():
        try:
            exercise(pin, directory, archives, assets, node)
        except Exception:
            traceback.print_exc()
            failed.append(pin["name"])
    assert not failed, failed
    print("PASS all six original packages in Command, two independent dispatches each")
