"""Synthetic local-model integration for unbound path grants and native Copilot review."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

library = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", P), ("approve", APPROVE), ("cancel", P)]


for name, args, result in (
    ("dc_open", [S], P), ("dc_open_agent_worker", [P], P),
    ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run_with_secret", [P, S, S, S, C.POINTER(Hooks), S], P),
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P),
):
    fn = getattr(library, name)
    fn.argtypes, fn.restype = args, result


def wire(value):
    return json.dumps(value).encode()


def decode(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        library.dc_free(raw)


def request(store, **fields):
    reply = decode(library.dc_workspace_request(store, wire(fields)))
    assert reply["ok"], reply
    return reply.get("data")


def tool(name, path=None, **args):
    if path is not None:
        args["path"] = str(path)
    return name, args


def read(path, **args):
    return tool("read_file", path, **args)


def write(path, text, expected_sha256="new"):
    return tool("write_file", path, text=text, expected_sha256=expected_sha256)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        incoming = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = incoming["messages"]
        last_user = max(i for i, msg in enumerate(messages) if msg["role"] == "user")
        prompt = messages[last_user]["content"]
        receipts = [msg["content"] for msg in messages[last_user:] if msg["role"] == "tool"]
        turn = self.server.turns[prompt]
        turn["requests"].append(incoming)
        turn["receipts"] = receipts
        calls = turn["calls"]
        msg = {"role": "assistant"}
        stream = incoming.get("stream")
        if len(receipts) < len(calls):
            name, args = calls[len(receipts)]
            msg["tool_calls"] = [dict(id=f"{turn['id']}-{len(receipts)}", type="function",
                                      function=dict(name=name, arguments=json.dumps(args)))]
            if stream:
                msg["tool_calls"][0]["index"] = 0
            finish = "tool_calls"
        else:
            msg["content"] = turn["answer"]
            finish = "stop"
        body = wire(dict(choices=[{"index": 0, ("delta" if stream else "message"): msg,
                                  "finish_reason": finish}]))
        if stream:
            body = b"data: " + body + b"\n\ndata: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def plan(server, prompt, calls=(), answer="FIXTURE_DONE"):
    row = dict(id=str(len(server.turns)), calls=calls, requests=[], receipts=[], answer=answer)
    server.turns[prompt] = row
    return row


def fixture(root, server):
    data, home, external, project = [root / name for name in ("data", "home", "external", "project")]
    for path in (data, home, external, project):
        path.mkdir(mode=0o700)
    os.environ["HOME"] = str(home)
    default = home / "Documents/Dunlin/default-ws"
    folder = external / "writable"
    folder.mkdir()
    file, neighbor = external / "大纲.md", external / "neighbor.txt"
    file.write_text("OUTLINE_FIXTURE")
    neighbor.write_text("NEIGHBOR_FIXTURE")
    (external / "link").symlink_to(file)
    (folder / "escape").symlink_to(external, target_is_directory=True)
    os.link(file, external / "hardlink")
    settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", protocol="chat",
                    model="fixture", stream=False, desktop_tools="ask", desktop_auth="none")
    store = library.dc_open(os.fsencode(data))
    assert store
    reviews = []
    expected = []
    problems = []

    @APPROVE
    def decision(_, name, args):
        try:
            assert name == b"temporary_path_access"
            review = json.loads(args)
            reviews.append(review)
            want, choice = expected.pop(0)
            assert review == want, (review, want)
            return choice() if callable(choice) else choice
        except Exception as error:
            problems.append(error)
            return 0

    hooks = Hooks(None, None, decision, None)

    def approve(path, choice, scope="file", access="read"):
        expected.append((dict(path=str(path), scope=scope, access=access), choice))

    def run(prompt, calls=(), chat="a", statuses=("completed",), answer="FIXTURE_DONE"):
        row = plan(server, prompt, calls, answer)
        worker = library.dc_open_agent_worker(store)
        assert worker
        try:
            reply = decode(library.dc_run_with_secret(worker, chat.encode(), wire(settings),
                                                      prompt.encode(), C.byref(hooks), b""))
        finally:
            library.dc_close(worker)
        assert not problems and not expected, (problems, expected, reply)
        assert reply["status"] in statuses, (reply, row["receipts"])
        row["outcome"] = reply
        return row

    def refused(prompt, call, reason):
        # Returned AH_DENIED is a settled tool observation. Explicit admission
        # refusal remains terminal, covered separately by desktop_grants.py.
        answer = "Fixture observed refusal; no write occurred."
        row = run(prompt, [call], answer=answer)
        assert len(row["requests"]) == 2 and len(row["receipts"]) == 1, row
        assert reason in row["receipts"][0], row["receipts"]
        assert row["outcome"] == dict(status="completed", text=answer), row["outcome"]

    try:
        for chat in ("a", "b"):
            assert library.dc_add_chat(store, chat.encode(), b"Owned chat", b"")
        chat = run("pure chat")
        assert not default.exists()
        schemas = {item["function"]["name"] for item in chat["requests"][0]["tools"]}
        assert {"read_file", "write_file", "request_directory_access"} <= schemas
        assert not {"shell", "exec", "job_run", "terminal"}.intersection(schemas)
        run("write default", [write("output.txt", "DEFAULT_A")])
        output = default / "chats/61/output.txt"
        assert output.read_text() == "DEFAULT_A"
        assert "DEFAULT_A" in str(run("default output absolute read", [read(output)])["receipts"])
        missing = run("other default absent", [read("output.txt")], chat="b")
        assert "DEFAULT_A" not in str(missing["receipts"])
        run("second default", [write("output.txt", "DEFAULT_B")], chat="b")
        assert (default / "chats/62/output.txt").read_text() == "DEFAULT_B"

        assert "unsafe" not in str(reviews)
        run("hardlink denied before approval", [read(file)])
        (external / "hardlink").unlink()
        approve(file, 1)
        approve(neighbor, 0)
        readback = run("task approval and sibling denial", [read(file, max_bytes=7), read(file, offset=7),
                                                            read(neighbor), read(neighbor)])
        assert len(readback["requests"]) == 5
        pages = [json.loads(value) for value in readback["receipts"][:2]]
        assert "".join(page["text"] for page in pages) == "OUTLINE_FIXTURE", pages
        assert "NEIGHBOR_FIXTURE" not in str(readback["receipts"])
        approve(file, 2)
        assert "OUTLINE_FIXTURE" in str(run("new task session grant", [read(file)])["receipts"])
        assert "OUTLINE_FIXTURE" in str(run("session reused", [read(file)])["receipts"])
        listed = run("single-file grant cannot list directory", [tool("list_files", external)])
        assert "neighbor.txt" not in str(listed["receipts"])
        approve(file, 0)
        assert "OUTLINE_FIXTURE" not in str(run("session isolated", [read(file)], chat="b")["receipts"])
        approve(file, 0, access="readWrite")
        refused("read cannot write", write(file, "changed"), "External access denied or revoked.")
        assert file.read_text() == "OUTLINE_FIXTURE"
        request(store, op="permissions.paths.revoke", chat="a")
        approve(file, 0)
        run("session revoked", [read(file)])

        def revoke_during_review():
            request(store, op="permissions.paths.revoke", chat="a")
            return 2

        approve(file, revoke_during_review)
        cancelled = run("revoke during review", [read(file), read(file)])
        assert "OUTLINE_FIXTURE" not in str(cancelled["receipts"])
        approve(folder, 2, "directory", "readWrite")
        target = folder / "result.txt"
        applied = run("directory write", [tool("request_directory_access", folder), write(target, "DIR_FIXTURE"),
                                          tool("list_files", folder)])
        assert "result.txt" in applied["receipts"][2] and "escape" not in applied["receipts"][2]
        assert target.read_text() == "DIR_FIXTURE"
        write_receipt = run("directory read", [read(target)])["receipts"]
        digest = json.loads(write_receipt[0])["sha256"]
        run("directory replace", [write(target, "UPDATED_FIXTURE", digest)])
        assert target.read_text() == "UPDATED_FIXTURE"
        approve(external / "outside.txt", 0, access="readWrite")
        refused("directory sibling", write(external / "outside.txt", "escape"), "External access denied or revoked.")
        refused("directory symlink", write(folder / "escape/escaped.txt", "escape"), "unsafe")
        run("directory dotdot", [write(str(folder) + "/../escaped.txt", "escape")], statuses=("completed", "invalid_arguments", "failed"))
        run("single symlink", [read(external / "link")])
        run("shell cannot access external", [tool("shell", command=f"cat {file}")], statuses=("completed", "failed"))
        run("exec cannot write external", [tool("exec", executable="/bin/sh", argv=["-c", f"touch {external}/spawned"])],
            statuses=("completed", "failed"))
        assert not any((external / name).exists() for name in ("outside.txt", "escaped.txt", "spawned"))
        assert request(store, op="chats.workspace.get", chat="a")["path"] == ""
        (project / "marker.txt").write_text("PROJECT_FIXTURE")
        request(store, op="projects.create", id="project", name="Project", path=str(project),
                instructions="", model="", policy="ask", context=[])
        assert library.dc_add_chat(store, b"project-chat", b"Project", os.fsencode(project))
        project_turn = run("bound project reads", [read("marker.txt")], chat="project-chat")
        assert "PROJECT_FIXTURE" in str(project_turn["receipts"])
        project.rename(root / "moved-project")
        missing_project = run("missing project chat", chat="project-chat")
        assert not missing_project["requests"][0].get("tools")
        binding = request(store, op="chats.workspace.get", chat="project-chat")
        assert binding["path"] == str(project) and binding["project"] == "project" and not binding["available"]
        print("PASS loopback: lazy output, bounded files, task/session expiry, revoke, isolation and missing project", flush=True)
    finally:
        library.dc_close(store)


def native(root, server, app, ax_tool):
    data, home = root / "native-data", root / "native-home"
    data.mkdir(mode=0o700)
    home.mkdir(mode=0o700)
    outline, denied = root / "native-outline.txt", root / "native-denied.txt"
    outline.write_text("NATIVE_ALLOWED_FILE")
    denied.write_text("NATIVE_DENIED_FILE")
    catalog = library.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        rows = decode(library.dc_identity_request(catalog, b'{"op":"list"}'))["data"]
        identity = next(row["directory"] for row in rows if row["selected"])
    finally:
        library.dc_identity_close(catalog)
    store = library.dc_open(os.fsencode(identity))
    try:
        model = dict(id="owned-model", name="Local fixture", model="fixture",
                     endpoint=f"http://127.0.0.1:{server.server_port}/v1", protocolName="chat",
                     maxOutput=256, authentication="none")
        request(store, op="config.save", revision=0, models=[model], providers=[])
    finally:
        library.dc_close(store)
    (Path(identity) / "settings.json").write_text(json.dumps(
        dict(profileID="owned-model", defaultProfileID="owned-model", theme="system", showReasoning=False)))
    allow_prompt, deny_prompt = f"读取 {outline}", f"读取 {denied}"
    allowed_turn = plan(server, allow_prompt, [read(outline)], "NATIVE_ALLOW_RESULT")
    denied_turn = plan(server, deny_prompt, [read(denied), read(denied)], "NATIVE_DENY_RESULT")
    session_prompt = f"在本会话中读取 {outline}"
    reuse_prompt = f"再次读取 {outline}"
    revoked_prompt = f"撤销后读取 {outline}"
    session_turn = plan(server, session_prompt, [read(outline)], "NATIVE_SESSION_RESULT")
    reuse_turn = plan(server, reuse_prompt, [read(outline)], "NATIVE_REUSE_RESULT")
    revoked_turn = plan(server, revoked_prompt, [read(outline)], "NATIVE_REVOKED_RESULT")
    with (root / "native-app.log").open("w") as log:
        process = subprocess.Popen([app, "--data-dir", str(data)], stdout=log, stderr=log,
                                   env=dict(os.environ, HOME=str(home), TMPDIR=str(root)))

        def ax(*args):
            return subprocess.check_output([ax_tool, str(process.pid), *args], text=True, timeout=6)

        def expect(*markers, absent=()):
            end = time.monotonic() + 13
            snapshot = ""
            while time.monotonic() < end:
                try:
                    snapshot = "\n".join(line for line in ax("dump").splitlines() if " AXMenuBar" not in line
                                         and (" AXMenu" not in line or " AXMenuButton" in line))
                except subprocess.CalledProcessError:
                    if process.poll() is not None:
                        raise
                    time.sleep(0.12)
                    continue
                if all(value in snapshot for value in markers) and not any(value in snapshot for value in absent):
                    return
                time.sleep(0.12)
            print(snapshot[-12000:], flush=True)
            raise AssertionError((markers, absent))

        def send(prompt):
            expect("chat.input", "chat.send")
            assert ax("set", "输入消息", prompt).strip() == "0"
            expect(prompt)
            assert ax("press", "chat.send").strip() == "0"

        try:
            time.sleep(0.6)
            expect("chat.new")
            assert ax("press", "chat.new").strip() == "0"
            send(allow_prompt)
            expect("允许读取这个文件", str(outline), "仅本次任务", "本会话有效", "approval.allowOnce")
            assert not allowed_turn["receipts"]
            assert ax("press", "approval.allowOnce").strip() == "0"
            expect("NATIVE_ALLOW_RESULT", "chat.send", absent=("approval.allowOnce", "chat.stop"))
            assert "NATIVE_ALLOWED_FILE" in str(allowed_turn["receipts"])
            send(deny_prompt)
            expect("允许读取这个文件", str(denied), "approval.deny")
            assert ax("press", "approval.deny").strip() == "0"
            expect("NATIVE_DENY_RESULT", "chat.send", absent=("approval.allowOnce", "chat.stop"))
            assert len(denied_turn["receipts"]) == 2 and "NATIVE_DENIED_FILE" not in str(denied_turn["receipts"])
            send(session_prompt)
            expect("approval.allowSession")
            assert ax("press", "approval.allowSession").strip() == "0"
            expect("NATIVE_SESSION_RESULT", "chat.send", absent=("approval.allowOnce", "chat.stop"))
            assert "NATIVE_ALLOWED_FILE" in str(session_turn["receipts"])
            send(reuse_prompt)
            expect("NATIVE_REUSE_RESULT", "chat.send", absent=("approval.allowOnce", "chat.stop"))
            assert "NATIVE_ALLOWED_FILE" in str(reuse_turn["receipts"])
            expect("permissions.mode", absent=("permissions.paths.revoke",))
            assert ax("press", "permissions.mode").strip() == "0"
            deadline = time.monotonic() + 5
            while "permissions.paths.revoke" not in ax("dump"):
                assert time.monotonic() < deadline, "temporary path action missing from permissions"
                time.sleep(0.1)
            assert ax("press", "permissions.paths.revoke").strip() == "0"
            send(revoked_prompt)
            expect("approval.deny")
            assert ax("press", "approval.deny").strip() == "0"
            expect("NATIVE_REVOKED_RESULT", "chat.send", absent=("approval.allowOnce", "chat.stop"))
            assert "NATIVE_ALLOWED_FILE" not in str(revoked_turn["receipts"])
            assert not (home / "Documents/Dunlin/default-ws").exists()
            print("PASS native Copilot: unbound approval resumes, denial, session reuse and revocation", flush=True)
        finally:
            process.terminate()
            process.wait(timeout=8)


with tempfile.TemporaryDirectory(prefix="owned-paths-") as directory, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    server.turns = {}
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = Path(directory).resolve()
        if len(sys.argv) == 4:
            native(root, server, *sys.argv[2:])
        else:
            fixture(root, server)
    finally:
        server.shutdown()
        thread.join(timeout=5)
