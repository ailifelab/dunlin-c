"""Exercise native AppKit approvals across a localhost MCP catalog reconnect."""
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import tempfile
from threading import Lock, Thread

from desktop_skill_draft_management import SDK
from macos_mcp_resource_approval import MODEL, seed

CHAT = "resource-chat"
PROMPTS = ("List the owned MCP catalog", "Retry the owned MCP catalog")
CALLS = ("native-catalog-disconnected", "native-catalog-reconnected")
ANSWERS = ("NATIVE_MCP_CATALOG_DISCONNECTED", "NATIVE_MCP_CATALOG_RECONNECTED")
DISCONNECT = object()


class Fixture:
    def __init__(self, catalog):
        self.catalog = catalog
        if catalog == "templates":
            self.method, self.key, self.identity_field = "resources/templates/list", "resourceTemplates", "uriTemplate"
        else:
            self.method, self.key, self.identity_field = "resources/list", "resources", "uri"
        self.lock = Lock()
        self.initializations = 0
        self.wire = []
        self.approvals = []
        self.model_requests = []
        self.errors = []

    def rows(self, prefix, page):
        name = f"{prefix}-{page}"
        suffix = "/{name}" if self.catalog == "templates" else ""
        return [{self.identity_field: f"fixture://native/{name}{suffix}", "name": name}]

    def pages(self, prefix):
        return [(self.method, {}), (self.method, {"cursor": f"{prefix}-page-2"})]

    def records(self):
        database = (self.identity / "conversations.sqlite").as_uri() + "?mode=ro"
        with closing(sqlite3.connect(database, uri=True)) as db:
            db.row_factory = sqlite3.Row
            rows = db.execute(
                """SELECT t.call_id, t.run, t.stage, t.outcome, t.grant_id,
                          t.result, t.result_sequence, g.allowed, g.status AS grant_status
                     FROM tool_records t JOIN grant_records g ON t.grant_id=g.id AND t.chat=g.chat
                    WHERE t.chat=? ORDER BY t.id""", (CHAT,)).fetchall()
        return [dict(row) for row in rows]

    def pending(self, path):
        attempt = len(self.approvals)
        assert attempt < 2 and path == ("/catalog-review/first", "/catalog-review/retry")[attempt], path
        assert self.wire == (self.pages("old") if attempt else []), self.wire
        assert len(self.model_requests) == 1 + attempt * 2, self.model_requests
        records = self.records()
        assert [row["call_id"] for row in records] == list(CALLS[:attempt + 1]), records
        row = records[-1]
        assert (row["stage"], row["allowed"], row["grant_status"]) == ("awaiting", 0, "awaiting"), row
        self.approvals.append(dict(call=row["call_id"], catalogRequests=len(self.wire),
                                   initializations=self.initializations, receipt=row))

    def mcp(self, request):
        method = request["method"]
        if "id" not in request:
            assert method == "notifications/initialized", method
            return None
        if method == "initialize":
            self.initializations += 1
            return dict(protocolVersion="2025-11-25", capabilities={"resources": {}},
                        serverInfo={"name": "Owned catalog fixture", "version": "1"})
        self.wire.append((method, request.get("params", {})))
        assert self.approvals, self.wire
        retry = len(self.approvals) == 2
        row = self.records()[-1]
        assert row["call_id"] == CALLS[retry] and row["grant_id"] == self.approvals[-1]["receipt"]["grant_id"], row
        assert (row["stage"], row["allowed"], row["grant_status"]) == ("running", 1, "issued_once"), row
        prefix = "fresh" if retry else "old"
        expected = self.pages("old") if retry else []
        page = len(self.wire) - len(expected)
        pages = self.pages(prefix)
        assert page in (1, 2) and self.wire == expected + pages[:page], self.wire
        if page == 2 and not retry:
            return DISCONNECT
        result = {self.key: self.rows(prefix, page)}
        if page == 1:
            result["nextCursor"] = pages[1][1]["cursor"]
        return result

    def model(self, request):
        turn, step = divmod(len(self.model_requests), 2)
        messages = request["messages"]
        user = max(index for index, row in enumerate(messages) if row["role"] == "user")
        assert turn < 2 and messages[user]["content"] == PROMPTS[turn], messages
        results = [row for row in messages[user + 1:] if row["role"] == "tool"]
        self.model_requests.append(dict(prompt=PROMPTS[turn], results=results))
        assert len(results) == step, results
        if step:
            result, = results
            assert result["tool_call_id"] == CALLS[turn], result
            expected = (dict(serverName="owned", **{self.key: self.rows("fresh", 1) + self.rows("fresh", 2)})
                        if turn else {"error": "mcp_resource_unavailable"})
            assert json.loads(result["content"]) == expected, result
            assert "fixture://native/old-" not in json.dumps(messages), messages
            return dict(role="assistant", content=ANSWERS[turn])
        prefix = f"mcp__resource_{self.catalog}_"
        alias, = [row["function"]["name"] for row in request["tools"]
                  if row["function"]["name"].startswith(prefix)]
        call = dict(id=CALLS[turn], type="function", function=dict(name=alias, arguments="{}"))
        return dict(role="assistant", content=None, tool_calls=[call])

    def verify(self):
        assert not self.errors, self.errors
        assert self.initializations == 3, self.initializations
        assert self.wire == self.pages("old") + self.pages("fresh"), self.wire
        assert [(row["call"], row["catalogRequests"], row["initializations"]) for row in self.approvals] == [
            (CALLS[0], 0, 2), (CALLS[1], 2, 3)], self.approvals
        assert [len(row["results"]) for row in self.model_requests] == [0, 1, 0, 1], self.model_requests
        receipts = self.records()
        assert [row["call_id"] for row in receipts] == list(CALLS), receipts
        assert len({row["run"] for row in receipts}) == len({row["grant_id"] for row in receipts}) == 2, receipts
        outcomes = ("execution_failed", "completed")
        for receipt, observation, outcome in zip(receipts, self.model_requests[1::2], outcomes):
            assert (receipt["stage"], receipt["outcome"], receipt["grant_status"]) == (
                "committed", outcome, "expired"), receipt
            assert receipt["result_sequence"] is not None, receipt
            assert json.loads(receipt["result"]) == json.loads(observation["results"][0]["content"]), receipt
        return receipts


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, status, body=b"", mime="application/json"):
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        fixture = self.server.fixture
        with fixture.lock:
            try:
                fixture.pending(self.path)
            except Exception as error:
                fixture.errors.append(repr(error))
                self.send_error(500)
                return
        self.reply(204)

    def do_POST(self):
        fixture = self.server.fixture
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            with fixture.lock:
                if self.path == "/mcp":
                    result = fixture.mcp(request)
                    if result is DISCONNECT:
                        self.connection.shutdown(socket.SHUT_RDWR)
                        self.close_connection = True
                        return
                    if result is None:
                        self.reply(202)
                        return
                    body = dict(jsonrpc="2.0", id=request["id"], result=result)
                else:
                    assert self.path == "/v1/chat/completions", self.path
                    message = fixture.model(request)
                    finish = "tool_calls" if "tool_calls" in message else "stop"
                    if request.get("stream"):
                        if "tool_calls" in message:
                            message["tool_calls"][0]["index"] = 0
                        frames = [dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
                                  dict(choices=[dict(index=0, delta={}, finish_reason=finish)])]
                        payload = "".join("data: " + json.dumps(frame) + "\n\n" for frame in frames)
                        self.reply(200, (payload + "data: [DONE]\n\n").encode(), "text/event-stream")
                        return
                    body = dict(choices=[dict(index=0, message=message, finish_reason=finish)])
                self.reply(200, json.dumps(body).encode())
        except Exception as error:
            with fixture.lock:
                fixture.errors.append(repr(error))
            self.send_error(500)


def add_chat(sdk, identity, workspace):
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned catalog chat", os.fsencode(workspace))
        sdk.get(store, "chats.update", id=CHAT, field="model", value=MODEL)
    finally:
        sdk.lib.dc_close(store)


def main():
    sdk_path, host, catalog, report = sys.argv[1:]
    assert sys.platform == "darwin" and __debug__ and catalog in ("list", "templates")
    fixture = Fixture(catalog)
    receipts = None
    try:
        with tempfile.TemporaryDirectory(prefix="dunlin-native-catalog-") as temporary, \
                ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            root = Path(temporary).resolve()
            data, workspace, home, tmp = (root / name for name in ("data", "workspace", "home", "tmp"))
            for directory in (data, workspace, home, tmp):
                directory.mkdir(mode=0o700)
            server.fixture = fixture
            endpoint = f"http://127.0.0.1:{server.server_port}"
            fixture.identity = seed(sdk_path, data, workspace, endpoint)
            add_chat(SDK(sdk_path), fixture.identity, workspace)
            env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(tmp),
                       XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"),
                       XDG_DATA_HOME=str(root / "xdg-data"))
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                subprocess.run([str(Path(host).resolve()), endpoint + "/mcp", catalog, "--data-dir", str(data)],
                               env=env, check=True, timeout=70)
                receipts = fixture.verify()
            finally:
                server.shutdown()
                thread.join()
    finally:
        evidence = dict(wire=fixture.wire, approvals=fixture.approvals, model=fixture.model_requests,
                        initializations=fixture.initializations, receipts=receipts, errors=fixture.errors)
        Path(report).write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + "\n")
    print(f"PASS native {fixture.method} disconnect and independently approved reconnect")


if __name__ == "__main__":
    main()
