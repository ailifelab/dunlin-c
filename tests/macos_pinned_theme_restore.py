"""以真实 C 宿主、单独的主题资料和原版页面核对恢复及显式覆盖。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from cli_desktop_plugins import call, owner, sdk
from desktop_plugin_http import plugin_http
from macos_pinned_dsh_install import check_package, pins


def page(db, client, command, mode, theme):
    script = Path(__file__).with_name("macos_pinned_theme_surface.mjs")
    args = [node, script, deps, assets / "web/runtime.js", mode, theme]
    result = None
    scope = {k: client[k] for k in ("source", "package", "version", "instance")}
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as process:
        print(json.dumps(client), file=process.stdin, flush=True)
        for row in process.stdout:
            data = json.loads(row)
            if "result" in data:
                result = data["result"]
                continue
            action, fields = data["method"], data["args"]
            if action in ("storage.read", "storage.write"):
                op = "extensions.clientStorage." + action.split(".")[1]
                value = call(db, op, **scope, **fields)
            elif action == "theme.presentation":
                value = call(db, "extensions.presentation.write", **scope, **fields)
            else:
                assert action in ("http", "http.pending", "http.body")
                if action == "http":
                    assert (fields["url"], fields["method"]) in {
                        ("/catppuccin/state", "GET"), ("/catppuccin/state", "PUT"),
                        ("/catppuccin/check-update", "GET")}
                value = command(action, fields)
            print(json.dumps(dict(id=data["id"], value=value)), file=process.stdin, flush=True)
        assert process.wait(timeout=10) == 0 and result is not None
    return result


def check(db, mode, theme, saved, expected):
    client, = call(db, "extensions.clients")
    assert client["upstreamClientSHA256"] == hashlib.sha256(original).hexdigest()
    assert client["presentationPublisher"] and client["slots"] == ["settings.general.item"]
    scope = {k: client[k] for k in ("source", "package", "version", "instance")}

    def command(action, fields):
        value = call(db, "extensions.command", **scope, command=action,
                     arguments=fields if action == "catppuccin_themes" else
                     dict(fields, _surface="appearance-" + mode + theme))
        assert value["ok"] and value["effectState"] == "reported"
        if action == "catppuccin_themes":
            assert value["data"]["ok"] and value["data"]["route"] == "/catppuccin/state"
        return value["data"]

    if mode != "restart":
        call(db, "extensions.clientStorage.write", **scope, value={})
        assert plugin_http(command, "/catppuccin/state", "PUT", {"skin": saved})["body"]["ok"]
    assert command("catppuccin_themes", {})["selected"] == saved
    # 两种输入分别覆盖发行包原始字节和正式 C 客户端的既有展示适配。
    if mode == "raw":
        client = dict(client, code=original.decode(), presentationPublisher=False)
    result = page(db, client, command, mode, theme)
    command("ui.close", {})
    catalogue = command("catppuccin_themes", {})
    selected = catalogue["selected"]
    stored = call(db, "extensions.clientStorage.read", **scope)
    print(mode, theme, "saved", saved, "selected", selected, "surface", result)
    assert selected == result["skin"] == stored.get("dsh-catppuccin:skin") == expected
    assert all(value == expected for value in result["writes"])
    if mode in ("pick", "clear"):
        assert result["before"] == result["writes"] == [expected]
    else:
        assert not result["before"]
    if mode in ("restart", "native", "empty") or theme in ("light", "dark"):
        assert not result["writes"] and not result["changes"]
    if theme == "system" and mode in ("raw", "hydrate", "direct"):
        assert result["changes"] == result["writes"] == [expected]
    if theme in ("system", expected) and expected is not None:
        title, = [entry["title"] for entry in catalogue["themes"] if entry["name"] == expected]
        assert title in result["selected"]
    assert not call(db, "extensions.faults")


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    cli, library, assets, archives, originals, deps = [Path(v).resolve(strict=True) for v in sys.argv[1:7]]
    node = str(Path(shutil.which("node")).resolve(strict=True))
    package = originals / "dsh-catppuccin-0.2.6"
    check_package(next(p for p in pins() if p["name"] == "dsh-catppuccin"), archives, package)
    original = (package / "lib/client.js").read_bytes()
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    with tempfile.TemporaryDirectory(prefix="owned-theme-") as tmp:
        home = Path(tmp).resolve()
        for key in ["HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"]:
            os.environ[key] = str(home)
        state = home / "state"
        state.mkdir(mode=0o700)
        with owner(state) as db:
            assert sdk.dc_bind_identity(db, b"local")
            call(db, "extensions.assets", path=str(assets))
            assert call(db, "compat.detect", node=node)["action"] == "reuse"
            assert call(db, "compat.enable", node=node)["healthy"]
            row, = call(db, "extensions.import", path=str(package))
            who = {field: row[field] for field in ("source", "package", "version")}
            call(db, "extensions.bind", **who, enabled=True, acceptHostPermissions=True)
            check(db, "direct", "system", "catppuccin-mocha", "catppuccin-mocha")
            check(db, "hydrate", "system", "catppuccin-mocha", "catppuccin-mocha")
            assert call(db, "extensions.quiesce")["closed"] == 1
        with owner(state) as db:
            call(db, "extensions.assets", path=str(assets))
            assert call(db, "extensions.restore")["restored"] == 1
            check(db, "restart", "system", "catppuccin-mocha", "catppuccin-mocha")
            check(db, "raw", "system", "catppuccin-macchiato", "catppuccin-macchiato")
            for theme in ("light", "dark"):
                check(db, "hydrate", theme, "catppuccin-frappe", "catppuccin-frappe")
            check(db, "empty", "system", None, None)
            check(db, "pick", "system", "catppuccin-mocha", "catppuccin-latte")
            check(db, "clear", "system", "catppuccin-mocha", None)
            check(db, "native", "catppuccin-latte", "catppuccin-latte", "catppuccin-latte")
            assert call(db, "extensions.quiesce")["closed"] == 1
    print("PASS original Catppuccin cold restore, durable storage, user selection and override")
