"""Read real files through the macOS desktop model route with no VM."""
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
EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)
CANCEL = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", EVENT), ("approve", APPROVE), ("cancelled", CANCEL)]


for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run_with_secret", [P, S, S, S, C.POINTER(Hooks), S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def wire(value):
    return json.dumps(value).encode()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        last = request["messages"][-1]
        if last["role"] == "user":
            name, args = self.server.operation
            message = dict(role="assistant", content=None, tool_calls=[
                dict(id="read-call", type="function", function=dict(name=name, arguments=json.dumps(args)))])
            finish = "tool_calls"
        else:
            if last["role"] == "tool":
                self.server.tool_results.append(last["content"])
            message = dict(role="assistant", content="Received file result")
            finish = "stop"
        body = wire(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check(root, peer, baseline):
    state, work, outside = (root / name for name in ("state", "work", "outside"))
    for folder in (state, work, outside):
        folder.mkdir(mode=0o700)
    (work / "main source.txt").write_text("FIXTURE_CODE_CONTENT_4927\n")
    (work / "preview.txt").write_text("FIRST_PREVIEW_LINE\nSECOND_PREVIEW_LINE\n")
    (outside / "file.txt").write_text("UNBOUND_CONTENT\n")
    (work / "external").symlink_to(outside, target_is_directory=True)
    (work / ".Env.local").write_text("NEVER_DISCLOSE_FIXTURE\n")
    (work / ".ssh").mkdir()
    (work / ".ssh" / "private.txt").write_text("NEVER_DISCLOSE_FIXTURE\n")
    (work / "credentials.json").write_text("NEVER_DISCLOSE_FIXTURE\n")
    (outside / "hardlink.txt").write_text("NEVER_DISCLOSE_FIXTURE\n")
    os.link(outside / "hardlink.txt", work / "hardlink.txt")
    db = sdk.dc_open(os.fsencode(state))
    assert db and sdk.dc_add_chat(db, b"chosen", b"Workspace", os.fsencode(work))
    approvals = []

    @APPROVE
    def refuse(_, name, args):
        approvals.append(name.decode())
        # The fixture never grants an effect, even with accepted test inputs.
        return 0

    hooks = Hooks(None, EVENT(), refuse, CANCEL())
    cfg = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="chat",
                    model="fixture", stream=False, desktop_tools="ask", desktop_auth="none"))
    peer.tool_results = []
    thread = threading.Thread(target=peer.serve_forever, daemon=True)
    thread.start()

    def turn(name, **args):
        approvals.clear()
        peer.tool_results.clear()
        peer.operation = name, args
        raw = sdk.dc_run_with_secret(db, b"chosen", cfg, b"Inspect the selected workspace", C.byref(hooks), b"")
        assert raw
        try:
            result = json.loads(C.string_at(raw))
            response = "\n".join(peer.tool_results)
            print(name, args, "approvals", approvals, "result", result["status"], response, flush=True)
            return response, result
        finally:
            sdk.dc_free(raw)

    try:
        response, _ = turn("read_file", path="main source.txt")
        assert "FIXTURE_CODE_CONTENT_4927" in response and not approvals
        if "--preview-baseline" in sys.argv[2:]:
            for command in ("head -n 1 preview.txt", "rg -n FIRST_PREVIEW_LINE .",
                            "grep -rn FIRST_PREVIEW_LINE ."):
                response, _ = turn("shell", command=command)
                assert approvals == ["shell"] and "FIRST_PREVIEW_LINE" not in response
            return
        response, result = turn("shell", command="ls -la")
        if baseline:
            assert "guest" in json.dumps(result) and "main source.txt" not in response, result
            response, _ = turn("shell", command="cat 'main source.txt'")
            assert approvals == ["shell"] and "FIXTURE_CODE_CONTENT_4927" not in response
            return
        assert "main source.txt" in response and ".Env.local" not in response and not approvals
        response, _ = turn("shell", command="pwd")
        assert str(work) in response and not approvals
        response, _ = turn("shell", command=f"cat '{work}/main source.txt'")
        assert "FIXTURE_CODE_CONTENT_4927" in response and not approvals
        response, _ = turn("exec", executable="/bin/cat", argv=["./main source.txt"])
        assert "FIXTURE_CODE_CONTENT_4927" in response and not approvals
        dot_failures = []
        for name, path_key in (("read_file", "path"), ("read", "file_path")):
            plain, _ = turn(name, **{path_key: "main source.txt"})
            assert "FIXTURE_CODE_CONTENT_4927" in plain and not approvals
            dotted, _ = turn(name, **{path_key: "./main source.txt"})
            assert not approvals
            if dotted != plain:
                dot_failures.append((name, dotted))
        assert not dot_failures, dot_failures
        for name, path_key in (("read_file", "path"), ("read", "file_path")):
            for path in ("./../outside/file.txt", "./.Env.local", "./external/file.txt",
                         "./hardlink.txt", "././main source.txt", "./" + str(work / "main source.txt")):
                blocked, _ = turn(name, **{path_key: path})
                assert not approvals and not any(marker in blocked for marker in
                    ("UNBOUND_CONTENT", "NEVER_DISCLOSE_FIXTURE", "FIXTURE_CODE_CONTENT_4927"))
        response, _ = turn("shell", command="head -n 1 preview.txt")
        assert not approvals and "FIRST_PREVIEW_LINE" in response and "SECOND_PREVIEW_LINE" not in response
        response, _ = turn("exec", executable="/usr/bin/head", argv=["-c", "5", str(work / "preview.txt")])
        assert not approvals and json.loads(response)["text"] == "FIRST"
        response, _ = turn("shell", command="head -1 -- ./preview.txt")
        assert not approvals and "FIRST_PREVIEW_LINE" in response and "SECOND_PREVIEW_LINE" not in response
        for command in ("rg -n FIRST_PREVIEW_LINE .", "grep -rn FIRST_PREVIEW_LINE .",
                        "grep -rEn '^FIRST_.*' preview.txt"):
            response, _ = turn("shell", command=command)
            assert not approvals and json.loads(response)["matches"] == [
                dict(path="preview.txt", lineNumber=1, line="FIRST_PREVIEW_LINE")]
        response, _ = turn("exec", executable="/opt/homebrew/bin/rg", argv=["--", "PREVIEW_LINE", "./preview.txt"])
        assert not approvals and len(json.loads(response)["matches"]) == 2
        response, _ = turn("shell", command="rg PREVIEW_LINE ./")
        assert not approvals and len(json.loads(response)["matches"]) == 2
        for name, args in (
            ("shell", dict(command="cat .Env.local")),
            ("read", dict(file_path=".ssh/private.txt")),
            ("read_file", dict(path=str(work / "credentials.json"))),
            ("shell", dict(command=f"cat '{outside}/file.txt'")),
            ("shell", dict(command="cat external/file.txt")),
            ("glob", dict(pattern="**/*")),
            ("grep", dict(pattern="NEVER_DISCLOSE_FIXTURE", include="**/*")),
            ("shell", dict(command="head -n 1 -- .Env.local")),
            ("shell", dict(command="head hardlink.txt")),
            ("shell", dict(command="rg NEVER_DISCLOSE_FIXTURE .")),
            ("shell", dict(command="rg UNBOUND_CONTENT external/file.txt")),
            ("shell", dict(command=f"rg UNBOUND_CONTENT '{outside}/file.txt'")),
        ):
            response, result = turn(name, **args)
            assert not approvals and not any(secret in response for secret in
                ("NEVER_DISCLOSE_FIXTURE", "UNBOUND_CONTENT", ".Env.local", "credentials.json", ".ssh/")), result
        for command in ("printf modified > unwanted.txt", "cat 'main source.txt' | wc -l",
                        "./cat 'main source.txt'", "head -n 1 preview.txt > unwanted.txt",
                        "rg FIRST_PREVIEW_LINE . | tee unwanted.txt", "./rg FIRST_PREVIEW_LINE .",
                        "rg --pre ./execute FIRST_PREVIEW_LINE .", "grep -r 'FIRST_.*' .",
                        "head -n 2001 preview.txt"):
            response, _ = turn("shell", command=command)
            assert approvals == ["shell"] and "FIXTURE_CODE_CONTENT_4927" not in response
        assert not (work / "unwanted.txt").exists()
        assert (work / "main source.txt").read_text() == "FIXTURE_CODE_CONTENT_4927\n"
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        thread.join()


with tempfile.TemporaryDirectory(prefix="macos-read-commands-") as tmp, \
        http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
    check(Path(tmp).resolve(), server, "--baseline" in sys.argv[2:])
