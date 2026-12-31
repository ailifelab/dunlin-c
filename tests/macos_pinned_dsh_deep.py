"""固定六包的离线跨项目只读检查。每次在新目录准备夹具，不使用外部模型。"""
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import sys
import threading
import traceback
from urllib.parse import quote

from cli_desktop_plugin_actions import terminal
from cli_desktop_plugins import bound, call, confirm, data, encode, extension, owner, run, sdk
from desktop_compatibility_engine import engine_copy
from desktop_fixture_sqlite import isolated_sqlite
from desktop_plugin_http import plugin_http
from macos_pinned_dsh_cli import cases, routes
from macos_pinned_dsh_install import check_package, pins


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def files():
    snapshot = {}
    for work in projects.values():
        for file in work.rglob("*"):
            assert not file.is_symlink()
            stat = file.stat()
            snapshot[str(file.relative_to(home))] = (
                stat.st_mode, stat.st_ino, stat.st_mtime_ns, sha(file.read_bytes()) if file.is_file() else "")
    return snapshot


def seed_messages(db):
    # 只用本机回环生成完整的问答记录，不写聊天表。服务关闭后才会装入插件。
    observed = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            obj = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert not obj.get("stream") and not obj.get("tools")
            last = obj["messages"][-1]
            assert last["role"] == "user" and last["content"] == question
            observed.append(question)
            msg = dict(role="assistant", content=answer)
            response = encode(dict(choices=[dict(index=0, message=msg, finish_reason="stop")]))
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

    with http.server.HTTPServer(("127.0.0.1", 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        settings = encode(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                               protocol="chat", stream=False, desktop_tools="noTools"))
        for i, chat in enumerate(("locked-chat", "alpha", "beta", "sibling")):
            # 每条用户消息都要有对应答复，不能让未结算回合抢先阻止插件加载。
            text = ["PRIVATE_" + chat + "_" + str(n) for n in range(2 * i)]
            for question, answer in zip(text[::2], text[1::2]):
                result = sdk.dc_run(db, chat.encode(), settings, question.encode(), None)
                assert result
                try:
                    state = json.loads(C.string_at(result))
                    assert state["status"] == "completed", (state["status"], state.get("error"))
                finally:
                    sdk.dc_free(result)
            pointer = sdk.dc_messages(db, chat.encode())
            assert pointer
            try:
                raw = C.string_at(pointer)
            finally:
                sdk.dc_free(pointer)
            assert [message["content"] for message in json.loads(raw)] == text
            history[chat] = (len(text), sha(raw))
        server.shutdown()
        worker.join(timeout=5)
        assert not worker.is_alive() and len(observed) == len(set(observed)) == 6
    assert len({digest for _, digest in history.values()}) == len(chats)
    print("PASS local chats 6 settled turns, 4 distinct histories, loopback stopped")


def setup():
    configs = {"dsh-project-manager": dict(projectSessionMode="inherit", landfill=False),
               "dsh-checkpoint-rewind": dict(provider="copy", snapshotDir=str(home / "snapshots"))}
    with owner(root) as db:
        assert sdk.dc_bind_identity(db, b"local")

        def workspace(op, **fields):
            return data(sdk.dc_workspace_request(db, encode(dict(op=op, **fields))))

        for name, work in projects.items():
            (work / "docs").mkdir(mode=0o700, parents=True)
            (work / (name + ".md")).write_text(name + " index\n")
            (work / "note.txt").write_text("资料-" + name + "\n")
            (work / ".hidden").write_text("not in the quick menu\n")
            (work / "docs" / "table.tsv").write_text(("资料\t" + name + "\n") * 15000)
            policy = "readOnly" if name == "locked" else "ask"
            workspace("projects.create", id=name, name="PRIVATE_PROJECT_" + name, path=str(work),
                      policy=policy, instructions="PRIVATE_GUIDANCE", context=[], model="local")
        for chat, name in chats.items():
            assert sdk.dc_add_chat(db, chat.encode(), ("PRIVATE_CHAT_" + chat).encode(), os.fsencode(projects[name]))
            workspace("chats.update", id=chat, field="project", value=name)
        seed_messages(db)
        expected = files()
        call(db, "extensions.assets", path=str(assets))
        assert call(db, "compat.detect", node=str(binary))["action"] == "reuse"
        assert call(db, "compat.enable", node=str(binary))["healthy"]
        for pin in pins():
            name = pin["name"]
            tree = originals / (name + "-" + pin["version"])
            verified = check_package(pin, archives, tree)
            row, = [p for p in call(db, "extensions.import", path=str(tree)) if p["package"] == name]
            assert not row["enabled"] and not row["active"]
            args = {key: row[key] for key in ("source", "package", "version")}
            rows = call(db, "extensions.bind", **args, enabled=True, acceptHostPermissions=True,
                        config=configs.get(name, {}))
            assert any(r["package"] == name and r["active"] for r in rows)
            refs[name] = bound(row)
            print("PIN", name, verified["version"], verified["files"], refs[name][-1])
        initial.update({c["package"]: c["instance"] for c in call(db, "extensions.clients")})
        assert len(initial) == 6 and set(initial) == set(refs) and not call(db, "extensions.faults")
        assert call(db, "extensions.quiesce")["closed"] == 6
    assert files() == expected
    return expected


def audit():
    with owner(root), closing(isolated_sqlite.connect(root / "conversations.sqlite")) as sql:
        return sql.execute("SELECT c.id,c.package,c.method,c.status,s.chat,s.instance "
                           "FROM extension_calls c LEFT JOIN extension_native_scopes s ON c.id=s.call "
                           "ORDER BY c.rowid").fetchall()


def missing_node():
    # 仅暂扣本轮单独复制的解释器，不能移动本机的 Node 或改系统 PATH。
    before = audit()
    held = binary.rename(binary.with_name("held-owned-node"))
    try:
        if mode == "command":
            for name, ref in refs.items():
                action, inputs, _ = cases[name]
                for request, body in [(("plugin-commands", *ref, *host), None),
                                      (("plugin-run", *ref, action, "chat", "alpha", "show", *host),
                                       encode(inputs) if inputs else None)]:
                    reply, _ = terminal(root, request, [], code=1, body=body)
                    assert "解释器" in reply["text"], (name, request[0], reply["text"])
            rows = run(root, "plugin-list")["plugins"]
            assert not run(root, "plugin-faults")["faults"]
        else:
            with owner(root) as db:
                call(db, "extensions.assets", path=str(assets))
                report = call(db, "extensions.restore")
                assert not report["restored"] and "dsh_saved_engine_unavailable" in report["errors"]
                assert not call(db, "compat.status")["healthy"] and not call(db, "extensions.clients")
                assert not call(db, "extensions.faults")
                rows = call(db, "extensions.list")
                assert all(not row["active"] and not row["versions"][0]["quarantined"] for row in rows)
        assert all(row["enabled"] for row in rows)
        assert {row["package"]: bound(row) for row in rows} == refs
        assert before == audit() and files() == original_files
        print("PASS", mode, "missing node, 6 enabled bindings preserved, no dispatch, no fault")
    finally:
        held.rename(binary)


def invoke(name, action, chat, inputs=None):
    ref = refs[name]
    command = ("plugin-run", *ref, action, "chat", chat, "show", *host)
    result, output = terminal(root, command, ["load", "run"], body=encode(inputs) if inputs else None)
    assert result["effectState"] == "reported" and result["shown"]
    shown = output.split("插件返回（不可信内容） ".encode(), 1)[1].splitlines()[0]
    assert len(shown) == result["resultBytes"] and sha(shown) == result["resultSha256"]
    assert b"PRIVATE_" not in shown and os.fsencode(home) not in shown
    payload = json.loads(shown)
    if name in routes:
        assert payload["ok"] and payload["route"] == routes[name]
    if action == "sidebar_files":
        assert not payload["truncated"]
        assert {entry["name"] for entry in payload["entries"]} == {"docs", "note.txt", chats[chat] + ".md"}
    elif action == "catppuccin_themes":
        assert payload["selected"] is None and len(payload["themes"]) == 4
        assert sorted(item["scheme"] for item in payload["themes"]) == ["dark"] * 3 + ["light"]
    elif action == "market_presets":
        assert payload["presets"] == [] and not payload["truncated"]
    elif action == "project_cards":
        assert payload["cards"] == [] and not payload["truncated"]
    elif action.startswith("slash:"):
        assert payload["result"] == {"kind": "success", "text": action[6:] + ": no checkpoints yet"}
    elif action in ("tool:canvas_state", "tool:view_canvas"):
        assert not payload["isError"] and payload["value"]["digest"]
        if action == "tool:canvas_state":
            assert not payload["value"]["connected"] and not payload["value"]["hasSelectionImage"]
            assert payload["value"]["nodeCount"] == payload["value"]["selectionCount"] == 0
        else:
            assert "attachment" not in payload["value"]
    else:
        raise AssertionError(action)
    rows = [row for row in audit() if row[1:3] == (name, action)]
    assert rows[-1][3:5] == ("reported", chat) and rows[-1][5]
    assert len(rows) == len({row[0] for row in rows}) == len({row[5] for row in rows})
    print("CALL", name, action, chat, result["resultBytes"], sha(shown), rows[-1][0], rows[-1][5])


def workbench(ref):
    snapshot = run(root, "plugin-workbench", *ref, "alpha")
    assert snapshot["projection"] == "native"
    # 同一身份的导航列表可以列出多个项目和会话，但不能携带正文、路径和标题。
    assert {item["id"] for item in snapshot["sessions"]} == set(chats)
    assert {item["workspaceId"] for item in snapshot["workspaces"]} == set(projects)
    assert {item["workspaceId"]: item["sessions"] for item in snapshot["workspaces"]} == {
        name: list(chats.values()).count(name) for name in projects}
    assert os.fsencode(home) not in encode(snapshot)
    for chat in chats:
        row = run(root, "plugin-session", *ref, "read", chat)
        assert row["chat"] == chat and (row["messages"], row["messagesHash"]) == history[chat]
        if chat == "locked-chat":
            assert row["messages"] == 0 and row["messagesHash"] == sha(b"[]")
        assert run(root, "plugin-jobs", *ref, chat)["jobs"] == []
    run(root, "plugin-session", *ref, "read", "absent", code=1)
    live, _ = terminal(root, ("plugin-workbench", *ref, "beta", *host), ["load", "run"])
    assert live["sessions"] == snapshot["sessions"] and live["workspaces"] == snapshot["workspaces"]
    print("PROJECTION", ref[1], len(chats), "distinct message hashes", len(projects), "workspaces")


def command_case(name):
    ref = refs[name]
    action, inputs, _ = cases[name]
    client = run(root, "plugin-client", *ref)
    managed = name == "dsh-catppuccin"
    assert client["storage"]["managedStorage"] == managed
    assert run(root, "plugin-storage", *ref)["storage"] == client["storage"]
    assert run(root, "plugin-presentation", *ref)["presentation"] == client["presentation"]
    menu, _ = terminal(root, ("plugin-commands", *ref, *host), ["load"])
    commands = {entry["command"] for entry in menu["commands"]}
    print("MENU", name, sorted(commands))
    assert action in commands and not any(c.startswith(("http", "route:", "ui.", "ws:")) for c in commands)
    before = audit()
    for target in ("absent", "locked-chat"):
        terminal(root, ("plugin-run", *ref, action, "chat", target, "show", *host), [], code=1,
                 body=encode(inputs) if inputs else None)
    assert audit() == before
    print("DENIED", name, "missing chat and read-only project before dispatch")
    if not managed:
        workbench(ref)
    else:
        run(root, "plugin-workbench", *ref, "alpha", code=1)
    invoke(name, action, "alpha", inputs)
    if name == "dsh-better-sidebar":
        invoke(name, action, "beta")
        invoke(name, action, "sibling")
    if name == "dsh-image-gen":
        assert "tool:view_canvas" in commands
        invoke(name, "tool:view_canvas", "beta")
    if name == "dsh-checkpoint-rewind":
        assert "slash:rewind" in commands
        invoke(name, "slash:rewind", "beta", {"input": "list brief"})
    assert not confirm(root, "plugin-disable", *ref[:3])["plugin"]["enabled"]
    before = audit()
    run(root, "plugin-client", *ref, code=1)
    terminal(root, ("plugin-commands", *ref, *host), [], code=1)
    terminal(root, ("plugin-run", *ref, action, "chat", "alpha", "show", *host), [], code=1,
             body=encode(inputs) if inputs else None)
    assert before == audit() and files() == original_files
    assert not run(root, "plugin-faults")["faults"]
    print("PASS signed Command", name, "disabled client, discovery and execution unavailable")


def sidebar(route, chat):
    def query(action, **fields):
        result = route("/sidebar/api/" + action, dict(sessionId=chat, **fields))
        assert result["ok"], (action, result.get("error"))
        return result["value"]
    work = projects[chats[chat]]
    location = query("session.cwd")
    assert location["sessionId"] == chat and location["cwd"] == str(work)
    top, nested = query("fs.trees", paths=[".", "docs"])["levels"]
    assert not any(level.get("error") or level["truncated"] for level in (top, nested))
    assert {f["name"] for f in top["entries"] if not f["name"].startswith(".")} == {
        "docs", "note.txt", work.name + ".md"}
    assert [f["name"] for f in nested["entries"]] == ["table.tsv"]
    note = query("fs.read", path="./note.txt")
    expected = (work / "note.txt").read_bytes()
    assert note["kind"] == "text" and note["content"].encode() == expected and note["size"] == len(expected)
    data = (work / "docs/table.tsv").read_bytes()
    output, offsets = bytearray(), [0]
    for _ in range(8):
        page = query("fs.readPage", path="./docs/table.tsv", offset=offsets[-1])
        assert page["kind"] == "text" and page["size"] == len(data) and page["encoding"] == "utf8"
        assert page["offset"] == offsets[-1] < page["nextOffset"] <= len(data)
        output.extend(page["text"].encode())
        offsets.append(page["nextOffset"])
        assert len(output) == offsets[-1]
        if page["eof"]:
            break
    assert len(offsets) > 2 and page["eof"] and bytes(output) == data
    print("PAGES", chat, work.name, sha(expected), offsets, sha(output))


def service_case(db, client, chat):
    name = client["package"]
    source, _, version, digest = refs[name]
    assert client["digest"] == digest and client["instance"] != initial[name]
    who = dict(source=source, package=name, version=version)

    def command(method, fields):
        result = call(db, "extensions.command", **who, instance=client["instance"],
                      chat=chat, command=method, arguments=fields)
        assert result["ok"] and result["effectState"] == "reported", (name, method, result.get("error"))
        return result["data"]

    def route(path, body=None):
        response = plugin_http(command, path, "GET" if body is None else "POST", body)
        assert response["status"] == 200
        value = response["body"]
        print("ROUTE", name, chat, path.split("?")[0], sorted(value), sha(encode(value)))
        return value

    if name == "dsh-better-sidebar":
        sidebar(route, chat)
    elif name == "dsh-catppuccin":
        assert route("/catppuccin/state") == {}
        assert call(db, "extensions.clientStorage.read", **who) == {}
        themes = call(db, "extensions.themes")
        assert len(themes) == len({item["preference"] for item in themes}) == 4
        for item in themes:
            ident = item["preference"]
            assert ident in {"catppuccin-" + key for key in ("latte", "mocha", "macchiato", "frappe")}
            # 宿主引用含适配器修订号，归档目录只含上游版本。
            raw = originals / (name + "-" + version.removesuffix("+dunlin.3")) / "themes" / (ident + ".json")
            theme = json.loads(raw.read_text())
            assert theme["id"] == ident and theme["colorScheme"] == item["scheme"]
            assert item["webTokens"] == theme["tokens"], (ident, len(item["webTokens"]), len(theme["tokens"]))
            print("THEME", ident, item["scheme"], len(item["webTokens"]))
    elif name == "dshmarket":
        assert route("/dsh-market/presets")["presets"] == []
        assert route("/dsh-market/snapshots")["snapshots"] == []
        prefs = route("/dsh-market/sidebar-entry")
        assert prefs["enabled"] is False and prefs["chosen"] is False
    elif name == "dsh-image-gen":
        health = route("/plugins/dsh-image-gen/settings-health")
        print("SETTINGS", health["settings"], health["liveSchema"])
        assert health["settings"] in {"live", "legacy", "unavailable"} and type(health["liveSchema"]) is bool
        stats = route("/plugins/dsh-image-gen/storage-stats", dict(attachmentIds=[]))
        for key in ("attachments", "requestImages", "orphans"):
            assert stats[key]["count"] == stats[key]["bytes"] == 0
        assert stats["orphans"]["ids"] == [] and stats["scannedAt"]
    elif name == "dsh-project-manager":
        base = "/_dsh/dsh-project-manager/"
        state = route(base + "state")
        assert state["ok"] and state["board"]["cards"] == [] and state["board"]["groups"] == []
        rev = state["rev"]
        delta = route(base + "state?since=" + quote(str(rev), safe=""))
        assert delta["ok"] and delta["rev"] == rev and delta["same"]
        session = route(base + "session?id=" + chat)
        assert session["ok"] and session["card"] is None
    elif name == "dsh-checkpoint-rewind":
        for action, arg in [("checkpoint", "list"), ("rewind", "list brief")]:
            value = command("slash:" + action, dict(input=arg))
            assert value["result"] == {"kind": "success", "text": action + ": no checkpoints yet"}
            print("SLASH", action, chat, value["result"]["text"])
    else:
        raise AssertionError(name)


def service():
    with owner(root) as db:
        call(db, "extensions.assets", path=str(assets))
        restored = call(db, "extensions.restore")
        assert restored["restored"] == 6 and not restored["failed"], restored
        clients = {item["package"]: item for item in call(db, "extensions.clients")}
        assert set(clients) == set(refs)
        for name, ref in refs.items():
            action, inputs, _ = cases[name]
            stale = extension(db, "extensions.command", source=ref[0], package=name, version=ref[2],
                              instance=initial[name], chat="alpha", command=action, arguments=inputs or {})
            assert not stale["ok"] and stale["error"] == "extension_instance_changed"
        print("PASS service 6 stale instances refused")
        for name, client in clients.items():
            try:
                for chat in ("alpha", "beta", "sibling"):
                    service_case(db, client, chat)
                    assert files() == original_files
                print("PASS service", name, "across three chats in one active plugin instance", client["instance"])
            except Exception:
                traceback.print_exc()
                failures.append(name)
        assert call(db, "extensions.quiesce")["closed"] == 6
        assert not call(db, "extensions.faults")
    rows = audit()
    assert len(rows) == len({row[0] for row in rows})
    assert all(row[3] == "reported" for row in rows)
    for name, client in clients.items():
        actions = [r for r in rows if r[1] == name and not r[2].startswith("plugins.")]
        assert actions and all(r[5] == client["instance"] for r in actions)
        assert {r[4] for r in actions} == {"alpha", "beta", "sibling"}
        print("AUDIT", name, len(actions), "reported, same active instance")


if __name__ == "__main__":
    assert sys.platform == "darwin" and __debug__
    os.umask(0o077)
    cli, lib, assets, archives, originals = (Path(arg).resolve(strict=True) for arg in sys.argv[1:6])
    mode, home = sys.argv[6], Path(sys.argv[7]).resolve()
    assert mode in {"command", "service"}
    assert home.parent == Path(__file__).resolve().parents[1] / "build/mac-dsh-live/deep"
    home.mkdir(mode=0o700)
    root = home / "state"
    root.mkdir(mode=0o700)
    for key in ("HOME", "CFFIXED_USER_HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME"):
        os.environ[key] = str(home)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    sdk.dc_messages.argtypes, sdk.dc_messages.restype = [C.c_void_p, C.c_char_p], C.c_void_p
    sdk.dc_run.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p]
    sdk.dc_run.restype = C.c_void_p
    binary = engine_copy(Path(shutil.which("node")).resolve(strict=True), home / "runtime")
    os.environ["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
    assert shutil.which("node") is None
    host = ("node-dsh", str(assets), str(binary))
    chats = {"alpha": "north", "sibling": "north", "beta": "south", "locked-chat": "locked"}
    projects = {name: home / name for name in sorted(set(chats.values()))}
    refs, initial, history = {}, {}, {}
    original_files = setup()
    missing_node()
    failures = []
    if mode == "command":
        for name in refs:
            try:
                command_case(name)
            except Exception:
                traceback.print_exc()
                failures.append(name)
            assert files() == original_files
    else:
        service()
    assert not failures, failures
    assert files() == original_files
    print("PASS", mode, len(refs), "originals", len(original_files), "unchanged fixture entries")
