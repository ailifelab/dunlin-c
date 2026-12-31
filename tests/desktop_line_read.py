"""Exercise numbered reads and scoped searches through the desktop Agent."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_run", [P, S, S, S, P], P),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

ToolCheck = C.CFUNCTYPE(C.c_int, P, S, P, C.POINTER(C.c_int), C.POINTER(C.c_int), P, C.c_size_t)
ToolCall = C.CFUNCTYPE(C.c_int, P, S, P, P, C.c_size_t, C.c_uint, C.POINTER(P))
ToolSchema = C.CFUNCTYPE(P, P)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Tools(C.Structure):
    _fields_ = [("ctx", P), ("schema", ToolSchema), ("check", ToolCheck), ("call", ToolCall)]


class Hooks(C.Structure):
    _fields_ = [("user", P), ("cancelled", Cancel), ("approve", P), ("event", P), ("now_ms", P)]


sdk.dc_project_tools_open.argtypes = [C.POINTER(Tools), S, S]
sdk.dc_project_tools_open.restype = C.c_int
sdk.dc_project_tools_close.argtypes = [C.POINTER(Tools)]
sdk.json_tokener_parse.argtypes = [S]
sdk.json_tokener_parse.restype = P
sdk.json_object_put.argtypes = [P]
sdk.json_object_put.restype = C.c_int
sdk.json_object_to_json_string.argtypes = [P]
sdk.json_object_to_json_string.restype = S


def raw_read(tools, args, budget=16384, name=b"read", hooks=None):
    pointer = sdk.json_tokener_parse(json.dumps(args).encode())
    output = P()
    try:
        status = tools.call(tools.ctx, name, pointer, hooks, budget, 2000, C.byref(output))
        return status, C.string_at(output).decode() if output else ""
    finally:
        sdk.json_object_put(pointer)
        sdk.dc_free(output)


def names(tools):
    schema = tools.schema(tools.ctx)
    try:
        return {item["function"]["name"] for item in json.loads(sdk.json_object_to_json_string(schema))}
    finally:
        sdk.json_object_put(schema)

requests = []
errors = []
results = {}
arguments = [
    ("window", dict(file_path="large.txt", offset=201, limit=2)),
    ("default", dict(file_path="brief.txt")),
    ("empty", dict(file_path="empty.txt")),
    ("long", dict(file_path="long.txt", limit=1)),
    ("glob", dict(pattern="**/*.md", path="docs")),
    ("sample", dict(pattern="*.txt", path="tree")),
    ("grep", dict(pattern="^ticket [0-9]+$", path="docs", include="*.{md,markdown}")),
]


def folded(path, field, number):
    return json.dumps(path) + "\n&lt;/parameter&gt;\n<parameter=" + field + ">\n" + str(number)


if sys.platform == "darwin":
    arguments.append(("folded", dict(file_path=folded("brief.txt", "limit", 1))))


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(request)
            if len(requests) == 1:
                schemas = {item["function"]["name"]: item["function"] for item in request["tools"]}
                assert schemas["read"]["parameters"]["required"] == ["file_path"]
                assert schemas["glob"]["parameters"]["required"] == schemas["grep"]["parameters"]["required"] == ["pattern"]
                message = dict(role="assistant", content=None, tool_calls=[
                    dict(type="function", id=label, function=dict(
                        name="read" if "file_path" in args else ("glob" if label == "sample" else label),
                        arguments=json.dumps(args)))
                    for label, args in arguments])
                finish = "tool_calls"
            else:
                for item in request["messages"]:
                    if item["role"] == "tool":
                        results[item["tool_call_id"]] = json.loads(item["content"])
                message, finish = dict(role="assistant", content="Verified line windows."), "stop"
            body = json.dumps(dict(choices=[dict(message=message, finish_reason=finish)])).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception as error:
            errors.append(repr(error))
            self.send_error(500)


with tempfile.TemporaryDirectory(prefix="dunlin-line-read-") as temporary, \
        http.server.HTTPServer(("127.0.0.1", 0), Model) as model:
    root = Path(temporary)
    workspace = root / "workspace"
    workspace.mkdir()
    # The first multibyte scalar straddles the 16 KiB read boundary. The file
    # exceeds the existing byte reader's 1 MiB input limit.
    prefix = b"x" * 16383 + "中\n".encode()
    (workspace / "large.txt").write_bytes(prefix + b"y" * 1048576 + b"\n" +
        b"row\n" * 198 + "第201行\r\n第202行\nlast".encode())
    (workspace / "brief.txt").write_bytes(b"one\r\n\nlast")
    (workspace / "empty.txt").write_bytes(b"")
    (workspace / "long.txt").write_bytes(b"x" * 8191 + "😀\nkept\n".encode())
    (workspace / "bad.txt").write_bytes(b"valid\n" + b"x" * 16377 + b"\xf0\x80\n")
    (workspace / "alias").symlink_to(workspace / "brief.txt")
    (workspace / "hardlink-source").write_text("owned")
    os.link(workspace / "hardlink-source", workspace / "hardlink")
    (workspace / "docs/sub").mkdir(parents=True)
    (workspace / "docs/top.md").write_text("header\nticket 51\r\nmiss")
    (workspace / "docs/sub/note.md").write_text("ticket 7")
    (workspace / "docs/skip.txt").write_text("ticket 123")
    (workspace / "docs/.hidden.md").write_text("ticket 123")
    (workspace / "docs/link.md").symlink_to(workspace / "docs/top.md")
    os.link(workspace / "hardlink-source", workspace / "docs/hard.md")
    os.mkfifo(workspace / "docs/pipe.md")
    (workspace / "tree/z").mkdir(parents=True)
    (workspace / "tree/a").mkdir()
    for index in range(103):
        file = workspace / ("tree/z/{:03d}.txt".format(index) if index < 102 else "tree/a/only.txt")
        file.touch()
        os.utime(file, (1600000000 + index, 1600000000 + index))
    tools = Tools()
    assert sdk.dc_project_tools_open(C.byref(tools), os.fsencode(workspace), b"readOnly")
    try:
        for args, diagnostic in [
            (dict(file_path="alias"), "unsafe"),
            (dict(file_path="../workspace/brief.txt"), "project-relative"),
            (dict(file_path="hardlink"), "one hard link"),
            (dict(file_path="bad.txt", limit=1), "UTF-8"),
            (dict(file_path="brief.txt", offset=4), "file length"),
            (dict(file_path="empty.txt", offset=2), "file length"),
            (dict(file_path="brief.txt", offset=0), "positive line offset"),
            (dict(file_path="brief.txt", limit=2001), "limit from 1 to 2000"),
            (dict(file_path="brief.txt", limit=None), "limit from 1 to 2000"),
        ]:
            status, message = raw_read(tools, args)
            assert status != 0 and diagnostic in message, (status, message)
        if sys.platform == "darwin":
            for field, value in [("limit", 0), ("limit", 2001), ("offset", 0), ("limit", "1x"),
                                 ("max_bytes", 2), ("offset", "18446744073709551616")]:
                assert raw_read(tools, dict(file_path=folded("brief.txt", field, value)))[0] != 0
            for unsafe in ("../workspace/brief.txt", "alias", "hardlink", "/brief.txt"):
                assert raw_read(tools, dict(file_path=folded(unsafe, "limit", 1)))[0] != 0
            wrapped = folded("brief.txt", "limit", 1)
            literal = "&lt;/parameter&gt;"
            (workspace / "&lt;").mkdir()
            (workspace / literal).write_text("literal")
            status, message = raw_read(tools, dict(file_path=literal))
            assert status == 0 and json.loads(message)["path"] == literal, message
            assert "limit" not in json.loads(message)
            assert raw_read(tools, dict(file_path=wrapped, limit=2))[0] != 0
            status, message = raw_read(tools, dict(file_path=folded(wrapped, "offset", 3)))
            assert status == 0 and json.loads(message)["lines"] == [dict(number=3, text="last")], message
            for path in ("./alias", "./hardlink", "./../workspace/brief.txt", ".//brief.txt"):
                status, message = raw_read(tools, dict(file_path=path))
                assert status != 0, (path, message)
            (workspace / "bom.txt").write_bytes(b"\xef\xbb\xbf")
            status, message = raw_read(tools, dict(file_path="./bom.txt"))
            assert status == 0 and json.loads(message)["totalLines"] == 0
            (workspace / "bom.txt").write_text("\ufeffone\n\ufefftwo", encoding="utf-8")
            status, message = raw_read(tools, dict(file_path="./bom.txt"))
            assert status == 0 and json.loads(message)["lines"] == [
                dict(number=1, text="one"), dict(number=2, text="\ufefftwo")]
            (workspace / "bom.txt").unlink()
            status, message = raw_read(tools, dict(file_path="brief.txt", offset=3))
            assert status == 0 and json.loads(message) == dict(
                path="brief.txt", offset=3, totalLines=3, lines=[dict(number=3, text="last")],
                eof=True, truncated=False, nextOffset=None)
            status, message = raw_read(tools, dict(file_path="empty.txt", offset=1))
            assert status == 0 and json.loads(message) == dict(
                path="empty.txt", offset=1, totalLines=0, lines=[], eof=True, truncated=False, nextOffset=None)
        status, message = raw_read(tools, dict(file_path="long.txt"), budget=128)
        assert status != 0 and "result budget" in message
        for name, args in [
            (b"grep", dict(pattern="[", path="docs")),
            (b"grep", dict(pattern="ticket", path="docs/pipe.md")),
            (b"grep", dict(pattern="ticket", path="docs/link.md")),
            (b"glob", dict(pattern="*", path="../")),
        ]:
            assert raw_read(tools, args, name=name)[0] != 0
        status, wire = raw_read(tools, dict(pattern="*.md", path="docs"), name=b"glob", budget=53)
        assert status == 0 and len(wire.encode()) <= 53 and json.loads(wire)["truncated"]
        status, wire = raw_read(tools, dict(pattern=r"^ticket \d+[[:space:]]*$", path="docs/top.md"), name=b"grep")
        assert status == 0 and json.loads(wire)["matches"] == [
            dict(path="docs/top.md", lineNumber=2, line="ticket 51"),
        ]
        polls = []

        @Cancel
        def cancel_search(_):
            polls.append(None)
            return len(polls) >= 2

        hooks = Hooks(None, cancel_search, None, None, None)
        status, message = raw_read(tools, dict(pattern="ticket", path="docs"),
                                   name=b"grep", hooks=C.byref(hooks))
        assert (status, message, len(polls)) == (2, "search cancelled", 2)
    finally:
        sdk.dc_project_tools_close(C.byref(tools))
    for policy in (b"ask", b"noTools"):
        assert sdk.dc_project_tools_open(C.byref(tools), os.fsencode(workspace), policy)
        try:
            search_tools = names(tools) & {"glob", "grep"}
            assert search_tools == ({"glob", "grep"} if policy == b"ask" else set())
            for name in (b"glob", b"grep"):
                status, _ = raw_read(tools, dict(pattern="*.md" if name == b"glob" else "ticket",
                                                 path="docs"), name=name)
                assert (status == 0) == (policy == b"ask")
        finally:
            sdk.dc_project_tools_close(C.byref(tools))
    config = dict(base_url=f"http://127.0.0.1:{model.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="readOnly", desktop_file_profile="dsh-rc3")
    thread = threading.Thread(target=model.serve_forever, daemon=True)
    thread.start()
    store = sdk.dc_open(os.fsencode(root))
    assert store
    try:
        assert sdk.dc_add_chat(store, b"line", b"Line read", os.fsencode(workspace))
        pointer = sdk.dc_run(store, b"line", json.dumps(config).encode(), b"Read numbered lines", None)
        assert pointer
        try:
            response = json.loads(C.string_at(pointer))
        finally:
            sdk.dc_free(pointer)
        assert response["status"] == "completed" and not errors, (response, errors)
        if sys.platform == "darwin":
            assert results["folded"]["lines"] == [dict(number=1, text="one")]
            assert results["folded"]["path"] == "brief.txt" and results["folded"]["nextOffset"] == 2
            batch = next(m["tool_calls"] for m in requests[1]["messages"] if m.get("tool_calls"))
            call = next(c for c in batch if c["id"] == "folded")
            projected = json.loads(call["function"]["arguments"])
            assert projected == dict(file_path="brief.txt", limit=1), projected
        assert results["window"] == dict(path="large.txt", offset=201, totalLines=203,
            truncated=True, nextOffset=203, **({"eof": False} if sys.platform == "darwin" else {}),
            lines=[dict(number=201,text="第201行"), dict(number=202,text="第202行")])
        assert results["default"]["lines"] == [
            dict(number=1, text="one"), dict(number=2, text=""), dict(number=3, text="last")]
        assert results["empty"]["totalLines"] == 0 and results["empty"]["lines"] == []
        assert results["long"]["lines"] == [dict(number=1, text="x" * 8191, truncated=True)]
        assert results["long"]["nextOffset"] == 2
        assert sorted(results["glob"]["paths"]) == [
            "docs/.hidden.md", "docs/sub/note.md", "docs/top.md"]
        assert results["glob"]["root"] == "docs" and not results["glob"]["truncated"]
        sample = results["sample"].copy()
        assert sample.pop("fullResult")["bytes"] > 0
        assert sample == dict(
            root="tree", paths=["tree/z/{:03d}.txt".format(i) for i in range(99)] + ["tree/a/only.txt"],
            truncated=True, total=103)
        assert sorted(results["grep"]["matches"], key=lambda row: row["path"]) == [
            dict(path="docs/.hidden.md", lineNumber=1, line="ticket 123"),
            dict(path="docs/sub/note.md", lineNumber=1, line="ticket 7"),
        ]
        assert (workspace / "docs/top.md").read_bytes() == b"header\nticket 51\r\nmiss"
        assert set(os.listdir(workspace / "docs")) == {
            "sub", "top.md", "skip.txt", ".hidden.md", "link.md", "hard.md", "pipe.md",
        }
    finally:
        sdk.dc_close(store)
        model.shutdown()
        thread.join()
print("PASS actual Agent workflow: numbered UTF-8 reads, scoped glob and grep, budgets, cancellation, policy and unchanged project files")
