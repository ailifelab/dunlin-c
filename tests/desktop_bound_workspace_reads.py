"""Exercise current desktop workspace context and actual file reads through a model peer."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading


sdk = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_workspace_request", [P, S], P),
    ("dc_run_with_secret", [P, S, S, S, P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def wire(value):
    return json.dumps(value).encode()


def decode(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        messages = request["messages"]
        last = messages[-1]
        if getattr(self.server, "recovery", None):
            proposals = self.server.recovery
            step = len(self.server.requests) - 1
            name, args = proposals[step] if step < len(proposals) else (None, None)
        elif last["role"] == "user" and self.server.operation:
            name, args = self.server.operation
        elif last["role"] == "tool" and self.server.follow_directory_page:
            page, _ = json.JSONDecoder().raw_decode(last["content"])
            tool_results = sum(message["role"] == "tool" for message in messages)
            assert page["truncated"] and page["nextAfter"]
            name, args = (("list_files", dict(path="large", after=page["nextAfter"], limit=1))
                          if tool_results == 1 else (None, None))
        else:
            name, args = None, None
        if name:
            message = dict(role="assistant", content=None, tool_calls=[
                dict(id=f"fixture-read-{len(messages)}", type="function",
                     function=dict(name=name, arguments=json.dumps(args)))])
            finish = "tool_calls"
        else:
            message = dict(role="assistant", content="Fixture checked.")
            finish = "stop"
        body = wire(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def test(root, peer):
    state, folder, sibling = (root / name for name in ("state", "work", "workspace-outside"))
    for item in (state, folder, sibling):
        item.mkdir(mode=0o700)
    (folder / "entry.txt").write_text("OWNED_BOUND_CONTENT\n")
    (sibling / "secret.txt").write_text("EXTERNAL_SHOULD_NEVER_LEAK\n")
    (folder / "escape").symlink_to(sibling, target_is_directory=True)
    db = sdk.dc_open(os.fsencode(state))
    assert db
    peer.requests = []
    thread = threading.Thread(target=peer.serve_forever, daemon=True)
    thread.start()

    def request(op, **fields):
        return decode(sdk.dc_workspace_request(db, wire(dict(op=op, **fields))))

    base_config = dict(base_url="http://127.0.0.1:{}/v1".format(peer.server_port), protocol="chat",
                       model="fixture", stream=False, desktop_tools="ask", desktop_auth="none",
                       max_output_bytes=16 * 1024)
    config = wire(base_config)
    legacy_config = wire(dict(base_config, desktop_file_profile="dsh-rc3"))

    def turn(chat, tool=None, *, follow_directory_page=False, settings=None, **args):
        start = len(peer.requests)
        peer.operation = (tool, args) if tool else None
        peer.follow_directory_page = follow_directory_page
        result = decode(sdk.dc_run_with_secret(db, chat.encode(), settings or config,
                                               b"Inspect the chosen folder", None, b""))
        exchanges = peer.requests[start:]
        assert exchanges, result
        context = "\n".join(m["content"] for m in exchanges[0]["messages"] if m["role"] == "system")
        responses = [m["content"] for exchange in exchanges[1:]
                     for m in exchange["messages"][-1:] if m["role"] == "tool"]
        return context, "\n".join(responses) + "\n" + json.dumps(result), exchanges[0].get("tools", [])

    try:
        assert sdk.dc_add_chat(db, b"ordinary", b"Ordinary", os.fsencode(folder))
        # 默认收敛面：模型只看到 shell；旧封装文件工具在其路径上拒绝且无效果。
        context, response, tools = turn("ordinary", "list_files", path=str(folder))
        names = {item["function"]["name"] for item in tools}
        assert "shell" in names and "list_files" not in names and "write_file" not in names, names
        assert "该工具已收敛到 shell" in response, response
        assert str(folder) in context and "ordinary chat" in context, context

        # DSH legacy profile 保留旧会话兼容工具；分页与范围断言继续逐项核对。
        assert sdk.dc_add_chat(db, b"legacy-ordinary", b"Ordinary", os.fsencode(folder))
        observed = []
        for tool, arguments, expected in (
            ("list_files", dict(path=str(folder)), "entry.txt"),
            ("read", dict(file_path=str(folder / "entry.txt")), "OWNED_BOUND_CONTENT"),
            ("read_file", dict(path=str(folder / "entry.txt")), "OWNED_BOUND_CONTENT"),
            ("glob", dict(pattern="*.txt", path=str(folder)), "entry.txt"),
            ("grep", dict(pattern="OWNED_BOUND_CONTENT", path=str(folder)), "OWNED_BOUND_CONTENT"),
            ("read_file", dict(path="entry.txt"), "OWNED_BOUND_CONTENT"),
        ):
            context, response, legacy_tools = turn("legacy-ordinary", tool, settings=legacy_config, **arguments)
            print(tool, arguments, response, flush=True)
            observed.append(expected in response)
            if tool == "list_files":
                entries, _ = json.JSONDecoder().raw_decode(response)
                assert isinstance(entries, list)
                assert "list_files" in {item["function"]["name"] for item in legacy_tools}
        assert all(observed), observed
        assert str(folder) in context and "ordinary chat" in context, context

        large = folder / "large"
        large.mkdir()
        names = [f"item-{i:04d}-{'x' * 40}.txt" for i in range(1005)]
        for name in reversed(names):
            (large / name).touch()
        (large / ".dunlin-hidden-marker").touch()
        (large / "escape").symlink_to(sibling, target_is_directory=True)

        def list_turn(chat_id, tool="list_files", settings=None, **arguments):
            # Keep page tests independent of how much history the provider accepts.
            assert sdk.dc_add_chat(db, chat_id.encode(), b"Directory page", os.fsencode(folder))
            _, response, _ = turn(chat_id, tool, settings=settings or legacy_config, **arguments)
            return response

        previous, received = None, []
        for index in range(25):
            parameters = dict(path="large")
            if previous is not None:
                parameters.update(after=previous, limit=200)
            response = list_turn(f"directory-page-{index}", **parameters)
            assert response.startswith("{"), response
            page, end = json.JSONDecoder().raw_decode(response)
            assert len(response[:end].encode()) <= 16 * 1024
            assert "entries" in page, response
            entries = page["entries"]
            assert entries and len(entries) <= (200 if previous is not None else 1000)
            assert all(row["path"] == f'large/{row["name"]}' and row["directory"] is False for row in entries)
            received.extend(row["name"] for row in entries)
            assert received == names[:len(received)]
            if not page["truncated"]:
                assert not page.get("nextAfter")
                break
            assert page["nextAfter"] == received[-1] and page["nextAfter"] != previous
            previous = page["nextAfter"]
        assert received == names, (len(received), len(names))

        response = list_turn("directory-shell", "shell", settings=config, command="ls -la large")
        shell_page, _ = json.JSONDecoder().raw_decode(response)
        if sys.platform == "darwin":
            assert shell_page["execution"] == "bounded_read_observation"
            assert shell_page["effectApplied"] is False and shell_page["exit_code"] == 0
            assert shell_page["outputLimitReached"] and names[0] in shell_page["output"]
            assert "EXTERNAL_SHOULD_NEVER_LEAK" not in shell_page["output"]
        else:
            assert shell_page["truncated"] and shell_page["entries"][0]["name"] == names[0]
        assert sdk.dc_add_chat(db, b"directory-one-entry", b"Directory page", os.fsencode(folder))
        _, response, tools = turn("directory-one-entry", "list_files", follow_directory_page=True,
                                  settings=legacy_config, path="large", limit=1)
        # DSH legacy 显式保留 list_files 分页；默认收敛面的模型清单断言在 ordinary 中核对。
        assert "list_files" in {item["function"]["name"] for item in tools}
        first_page, first_end = json.JSONDecoder().raw_decode(response)
        assert [row["name"] for row in first_page["entries"]] == names[:1]
        assert first_page["truncated"] and first_page["nextAfter"] == names[0]
        second_page, _ = json.JSONDecoder().raw_decode(response[first_end:].lstrip())
        assert [row["name"] for row in second_page["entries"]] == names[1:2]
        assert second_page["truncated"] and "Fixture checked." in response
        response = list_turn("directory-after-end", path="large", after=names[-1], limit=1)
        empty_page, _ = json.JSONDecoder().raw_decode(response)
        assert empty_page["entries"] == [] and empty_page["truncated"] is False
        for index, arguments in enumerate((
            dict(path="large", limit=0), dict(path="large", limit=1001), dict(path="large", limit=True),
            dict(path="large", after="../escape"), dict(path="large/escape", limit=1),
        )):
            response = list_turn(f"directory-invalid-{index}", **arguments)
            assert "Invalid arguments" in response or "inaccessible" in response, response
            assert "secret.txt" not in response
        print("PASS large directories return bounded pages, resume in order and keep the shell alias and scope checks")

        for path in (sibling / "secret.txt", folder / ".." / sibling.name / "secret.txt",
                     folder / "escape" / "secret.txt"):
            _, response, _ = turn("legacy-ordinary", "read_file", settings=legacy_config, path=str(path))
            assert "EXTERNAL_SHOULD_NEVER_LEAK" not in response, response
            assert "Invalid arguments" in response or "inaccessible" in response, response
        _, response, _ = turn("legacy-ordinary", "write_file", settings=legacy_config,
                               path=str(folder / "unexpected"), text="secret effect", expected_sha256="new")
        if sys.platform == "darwin":
            assert json.loads(response)["status"] == "denied", response
        else:
            assert "Invalid arguments" in response, response
        assert not (folder / "unexpected").exists()

        project = request("projects.create", id="p", name="Project", path=str(sibling),
                          instructions="", model="", policy="readOnly", context=[])
        assert project["ok"], project
        assert sdk.dc_add_chat(db, b"project", b"Project", os.fsencode(sibling))
        context, response, tools = turn("project", "read_file", path=str(sibling / "secret.txt"))
        assert str(sibling) in context and "project chat" in context, context
        assert "EXTERNAL_SHOULD_NEVER_LEAK" in response, response
        assert "write_file" not in {item["function"]["name"] for item in tools}

        assert sdk.dc_add_chat(db, b"unbound", b"Unbound", b"")
        context, response, tools = turn("unbound")
        assert "no project binding" in context and "Fixture checked." in response, response
        names = {item["function"]["name"] for item in tools}
        assert {"read_file", "write_file", "list_files", "request_directory_access"} <= names, names
        assert not names.intersection({"read", "exec", "shell"}), names
        print("PASS ordinary, project and unbound context, real contained reads and no path/permission escape")
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        thread.join()


def test_recovery(root, peer, case):
    state, folder = root / "state", root / "work"
    state.mkdir(mode=0o700)
    folder.mkdir()
    (folder / "entry.txt").write_text("OWNED_ROOT")
    (folder / "nested").mkdir()
    (folder / "nested" / "inner.txt").touch()
    (folder / "escape").symlink_to(root, target_is_directory=True)
    bound = case != "unbound"
    operations = {
        "dot": [("list_files", {"path": "."}), ("list_files", {"path": "./"})],
        "empty-cursor": [("list_files", {"path": ".", "after": "", "limit": 1000}),
                         ("list_files", {"path": "", "after": ""})],
        "absolute": [("list_files", {"path": str(folder) + "/"}),
                     ("list_files", {"path": "./nested/"})],
        "missing": [("list_files", {"path": "missing"}), ("list_files", {"path": ""})],
        "symlink": [("list_files", {"path": "escape"}), ("list_files", {"path": ""})],
        "unbound": [("shell", {"command": "touch must-not-exist"}),
                    ("write_file", {"path": "must-not-exist", "text": "blocked", "expected_sha256": "new"})],
    }
    peer.recovery, peer.requests = operations[case], []
    server = threading.Thread(target=peer.serve_forever, daemon=True)
    server.start()
    db = sdk.dc_open(os.fsencode(state))
    assert db
    try:
        assert sdk.dc_add_chat(db, b"chat", b"Owned recovery", os.fsencode(folder) if bound else b"")
        settings = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="chat",
                             model="fixture", stream=False, desktop_tools="ask", desktop_auth="none"))
        outcome = decode(sdk.dc_run_with_secret(db, b"chat", settings, b"Check the folder context", None, b""))
        print(case, outcome, "model requests", len(peer.requests), flush=True)
        assert outcome["status"] == "completed" and outcome["text"] == "Fixture checked.", outcome
        assert len(peer.requests) == 3
        results = [request["messages"][-1] for request in peer.requests[1:]]
        for request, result in zip(peer.requests[1:], results):
            assert result["role"] == "tool"
            assert result["tool_call_id"] == request["messages"][-2]["tool_calls"][0]["id"]
        if bound:
            if case in ("missing", "symlink"):
                assert "directory inaccessible" in results[0]["content"]
            else:
                assert "entry.txt" in results[0]["content"]
            assert ("inner.txt" if case == "absolute" else "entry.txt") in results[1]["content"]
        else:
            names = {item["function"]["name"] for item in peer.requests[0].get("tools", [])}
            assert not names.intersection({"list_files", "read_file", "shell", "write_file"})
            assert all("no working folder" in result["content"] for result in results)
            from desktop_fixture_sqlite import connect
            with connect(state / "conversations.sqlite") as db_view:
                records = db_view.execute("SELECT name,stage FROM tool_records ORDER BY id").fetchall()
            assert records == [("shell", "not_executed"), ("write_file", "not_executed")], records
            assert not list(root.rglob("must-not-exist"))
        print("PASS", case)
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        server.join()


with tempfile.TemporaryDirectory(prefix="owned-bound-workspace-") as temporary, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
    root = Path(temporary).resolve()
    if len(sys.argv) > 2:
        test_recovery(root, server, sys.argv[2])
    else:
        test(root, server)
