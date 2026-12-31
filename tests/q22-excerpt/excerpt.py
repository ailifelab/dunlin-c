"""只用公共桌面服务和真实命令，聊天由无工具的私有本地应答生成。"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading

assert __debug__ and sys.flags.isolated and sys.platform == "darwin"
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cli_desktop_knowledge as kb

sdk = kb.sdk
for name, args, result in (
    ("dc_run", [kb.P, kb.S, kb.S, kb.S, kb.P], kb.P),
    ("dc_messages", [kb.P, kb.S], kb.P), ("dc_chats", [kb.P], kb.P),
    ("dc_delete_chat", [kb.P, kb.S], kb.I),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def decode(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


class Reply(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        answer = dict(role="assistant", content="PRIVATE_QUOTE assistant")
        data = json.dumps(dict(choices=[dict(index=0, message=answer, finish_reason="stop")])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def source(root):
    quote = "PRIVATE_QUOTE 来源海港"
    with http.server.HTTPServer(("127.0.0.1", 0), Reply) as server:
        settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="offline",
                        protocol="chat", stream=False, max_tokens=128, desktop_tools="noTools")
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with kb.store(root) as db:
                assert sdk.dc_bind_identity(db, b"local")
                result = decode(sdk.dc_run(db, b"chat", json.dumps(settings).encode(), quote.encode(), None))
                assert result["status"] == "completed", result["status"]
                user, assistant = decode(sdk.dc_messages(db, b"chat"))
                assert user["sequence"] == 0 and user["content"] == quote
                assert user["sourceHash"] == hashlib.sha256(quote.encode()).hexdigest()
                return quote, user["sourceHash"], assistant["sourceHash"]
        finally:
            server.shutdown()
            thread.join()


def main():
    base = Path.cwd()
    assert base.parent.parent.name == "excerpt" and os.environ["HOME"] == str(base/"home")
    root = kb.seed(base)
    quote, digest, second = source(root)
    query = ("--revision", "1", "knowledge-memory-evidence")

    def add(item, *options, seq=0, sha=digest, code=0, identity="local", subject="local", scope="global"):
        return kb.invoke(root, "--stdin", "knowledge-memory-from", item, subject, "fact", scope,
                         "chat", str(seq), sha, *options, body=b"PRIVATE_TEXT candidate",
                         code=code, identity=identity)

    def graph(op, **args):
        with kb.store(root) as db:
            assert sdk.dc_bind_identity(db, b"local")
            return kb.request(sdk.dc_identity_knowledge_call, db, op, **args)

    def edge(item):
        row, = graph("graph.neighbors", id=item, type="derivedFrom")
        return row["id"]

    assert not add("legacy")["independent"]
    print("PASS legacy default linked")
    assert add("kept", "independent")["independent"]
    help_text = json.loads(subprocess.check_output([kb.cli, "--json", "help"], timeout=10))["help"]
    assert "SHA256 [EXPIRY_UNIX] [linked|independent]" in help_text
    assert not add("explicit", "linked")["independent"]
    expiry = "4102444800"
    assert add("dated", expiry)["expiresAt"] == int(expiry)
    assert not add("bound", expiry, "linked")["independent"]
    dated = add("retained", expiry, "independent")
    assert dated["independent"] and dated["expiresAt"] == int(expiry)
    assert not add("separate", "linked", seq=1, sha=second)["userSource"]
    assert not add("chatold", scope="chat:chat")["independent"]
    add("invalid", "independent", scope="chat:chat", code=64)
    add("invalid", expiry, "independent", scope="chat:chat", code=64)
    # 先存独立项再存随删项，描述对象、说话人和持有身份必须分别保留。
    graph("memory.subject.add", id="reader", kind="person", name="Reader")
    project = dict(scope="project:proj", subject="reader", seq=1, sha=second)
    assert add("projectkeep", "independent", **project)["subject"] == "reader"
    assert not add("projectdrop", **project)["independent"]
    project_edge = edge("projectkeep")
    assert project_edge == edge("projectdrop") and project_edge != edge("separate")
    shared = edge("legacy")
    solo = edge("separate")
    assert shared != solo
    for item in ("legacy", "kept", "explicit", "dated", "bound", "retained"):
        assert edge(item) == shared
        saved = kb.invoke(root, *query, item)
        assert saved["linked"] and saved["hasQuote"] and saved["userSource"]
        assert saved["sourceHash"] == digest and saved["sourceChat"] == "chat" and saved["sourceSequence"] == 0
    print("PASS two roles, shared evidence, explicit policies with and without expiry")
    for options in (("keep",), ("linked", "independent"), ("independent", expiry), ("-1", "linked"),
                    (expiry, "independent", "linked"), ("independent", "independent")):
        add("invalid", *options, code=64)
    kb.invoke(root, "--stdin", "knowledge-memory-add", "invalid", "local", "fact", "global",
              "independent", body=b"PRIVATE_TEXT", code=64)
    add("invalid", "independent", sha="0"*64, code=1)
    add("invalid", "independent", subject="missing", code=1)
    kb.invoke(root, "knowledge-memory-get", "invalid", code=1)
    add("invalid", "independent", identity="other", code=69)
    kb.switch(root, "other")
    add("invalid", "independent", code=69)
    add("invalid", "independent", identity="other", subject="other", code=1)
    kb.invoke(root, *query, "kept", identity="other", code=1)
    kb.invoke(root, "knowledge-graph-get", shared, identity="other", code=1)
    kb.switch(root, "local")
    print("PASS invalid retention, hash, subject and identity refused")
    with kb.store(root) as db:
        assert sdk.dc_bind_identity(db, b"local")
        assert sdk.dc_delete_chat(db, b"chat")
        assert not decode(sdk.dc_chats(db))
    for item in ("legacy", "explicit", "dated", "bound", "separate", "invalid", "projectdrop", "chatold"):
        kb.invoke(root, "knowledge-memory-get", item, code=1)
    kb.invoke(root, "knowledge-graph-get", solo, code=1)
    for item in ("kept", "retained"):
        node = graph("graph.get", id=item)
        assert node["independent"] and node["body"]["sourceQuote"] == quote
        assert node["sourceChat"] == "chat" and node["sourceHash"] == digest and node["sourceSequence"] == 0
        assert edge(item) == shared
        assert kb.invoke(root, *query, item)["hasQuote"]
    evidence = graph("graph.get", id=shared)
    assert evidence["independent"] and evidence["body"]["quote"] == quote
    saved = graph("graph.get", id="projectkeep")
    assert saved["owner"] == "local" and saved["body"]["subject"] == "reader"
    assert saved["body"]["sourceRole"] == "assistant" and saved["scopeID"] == "proj"
    assert saved["sourceHash"] == second and saved["sourceSequence"] == 1
    assert edge("projectkeep") == project_edge
    assert graph("graph.get", id=project_edge)["body"]["quote"] == "PRIVATE_QUOTE assistant"
    print("PASS independent-first project pair, owner local, subject reader, assistant attribution")
    add("invalid", "independent", code=1)
    kb.switch(root, "other")
    kb.invoke(root, *query, "kept", identity="other", code=1)
    kb.invoke(root, *query, "projectkeep", identity="other", code=1)
    kb.invoke(root, "knowledge-graph-get", shared, identity="other", code=1)
    print("PASS ordinary deletion, linked-only evidence removed, shared evidence retained, other identity excluded")


if __name__ == "__main__":
    main()
