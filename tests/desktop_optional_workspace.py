"""Optional ordinary workspace through real desktop storage and a loopback model."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect

library = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run_with_secret", [P, S, S, S, P, S], P), ("dc_messages", [P, S], P),
):
    function = getattr(library, name)
    function.argtypes, function.restype = args, result


def wire(value):
    return json.dumps(value).encode()


def decoded(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        library.dc_free(raw)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(data)
        messages = data["messages"]
        if messages[-1]["role"] == "user" and messages[-1]["content"] == "READ_BOUND_FOLDER":
            message = dict(role="assistant", content=None, tool_calls=[
                dict(id="owned-read", type="function", function=dict(
                    name="read_file", arguments='{"path":"marker.txt"}'))])
            reason = "tool_calls"
        else:
            message = dict(role="assistant", content="Reply committed.")
            reason = "stop"
        body = wire(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix="owned-optional-workspace-") as directory, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    root = Path(directory).resolve()
    data, first, second = (root / name for name in ("data", "first", "second"))
    for folder in (data, first, second):
        folder.mkdir(mode=0o700)
    (first / "marker.txt").write_text("FIRST_ROOT_ONLY")
    (second / "marker.txt").write_text("SECOND_ROOT_ONLY")
    server.requests = []
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    handle = library.dc_open(os.fsencode(data))
    assert handle

    def request(op, **fields):
        return decoded(library.dc_workspace_request(handle, wire(dict(op=op, **fields))))

    def view(chat="ordinary"):
        response = request("chats.workspace.get", chat=chat)
        assert response["ok"], response
        return response["data"]

    def preview(path, chat="ordinary"):
        return request("chats.workspace.preview", chat=chat, path=str(path))

    def apply(review):
        assert review["ok"], review
        fields = "chat path device inode project bindingRevision projectRevision historyHash".split()
        return request("chats.workspace.apply", **{key: review["data"][key] for key in fields})

    def turn(text):
        settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", protocol="chat",
                        model="owned", stream=False, desktop_tools="ask", desktop_auth="none")
        reply = decoded(library.dc_run_with_secret(handle, b"ordinary", wire(settings), text.encode(), None, b""))
        assert reply["status"] == "completed", reply

    def verify_unbound_tools():
        tools = {item["function"]["name"] for item in server.requests[-1].get("tools", [])}
        assert not tools.intersection({"read", "grep", "glob",
                                       "exec", "shell", "inspect_environment", "job_run"}), tools
        assert {"read_file", "write_file", "request_directory_access", "list_files", "web_fetch"} <= tools, tools

    try:
        assert library.dc_add_chat(handle, b"ordinary", b"Ordinary", b"")
        original = view()
        assert original["path"] == "" and original["project"] == "" and not original["available"]
        turn("First ordinary message")
        verify_unbound_tools()
        assert request("chats.update", id="ordinary", field="draft", value="KEEP_DRAFT")["ok"]
        assert preview(data)["error"] == "invalid_workspace_path"
        stale = preview(second)
        assert apply(preview(first))["ok"]
        assert not apply(stale)["ok"]
        assert view()["project"] == "" and view()["path"] == str(first)
        turn("READ_BOUND_FOLDER")
        assert "FIRST_ROOT_ONLY" in json.dumps(server.requests[-1])
        assert "SECOND_ROOT_ONLY" not in json.dumps(server.requests[-1])

        cleared = preview("")
        assert cleared["ok"] and cleared["data"]["canApply"], cleared
        retained = decoded(library.dc_messages(handle, b"ordinary"))
        with connect(data / "conversations.sqlite") as database:
            checkpoint = database.execute("SELECT state FROM chats WHERE id='ordinary'").fetchone()[0]
            active = json.loads(checkpoint)
            active["active"] = True
            database.execute("UPDATE chats SET state=? WHERE id='ordinary'", (json.dumps(active),))
        assert not apply(cleared)["ok"] and not preview("")["data"]["canApply"]
        with connect(data / "conversations.sqlite") as database:
            database.execute("UPDATE chats SET state=? WHERE id='ordinary'", (checkpoint,))
        assert request("chats.update", id="ordinary", field="draft", value="KEEP_DRAFT")["ok"]
        assert apply(cleared)["ok"] and not apply(cleared)["ok"]
        assert decoded(library.dc_messages(handle, b"ordinary")) == retained
        assert request("chats.metadata", id="ordinary")["data"]["draft"] == "KEEP_DRAFT"
        library.dc_close(handle)
        handle = library.dc_open(os.fsencode(data))
        assert handle and view()["path"] == ""
        turn("Ordinary after clearing")
        verify_unbound_tools()

        project = request("projects.create", id="project", name="Owned project", path=str(second),
                          instructions="", model="", policy="ask", context=[])
        assert project["ok"], project
        assert library.dc_add_chat(handle, b"project-chat", b"Project chat", os.fsencode(second))
        assert preview("", "project-chat")["error"] == "project_workspace_required"
        assert apply(preview(second))["ok"] and view()["project"] == ""
        assert view("project-chat")["project"] == "project"
        print("PASS rootless chat, selected root read, stale/private/active rejection, clear, cold reopen and project membership")
    finally:
        if handle:
            library.dc_close(handle)
        server.shutdown()
        worker.join(timeout=5)
