"""B11，在本机 TLS 回环提供固定状态，独立进程中的合成读取器替代钥匙串。"""
from contextlib import contextmanager, closing
import hashlib
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from permissions import controls, grants, swift, log, trace, identity, home


class Issuer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        response = {"retry": 503, "manual": 403, "ok": 200, "rotate": 200, "batch": 503, "locked": 200}
        route = self.path.removeprefix("/")
        body = self.rfile.read(int(self.headers["Content-Length"]))
        assert self.client_address[0] == "127.0.0.1" and not self.headers.get("Authorization")
        assert body == b"token=test-only" and route in response
        self.server.requests.append(route)
        log("LOCAL TLS POST", route, response[route], "verified synthetic body")
        if route == "rotate":
            self.server.flag.write_text(json.dumps(dict(
                endpoint="https://127.0.0.1:%d/rotate" % self.server.server_port, token="replacement")))
        self.send_response(response[route])
        self.send_header("Content-Length", "0")
        self.end_headers()


@contextmanager
def issuer(base):
    cert, key = base / "temporary.pem", base / "temporary.key"
    openssl = Path("/opt/homebrew/opt/openssl@3/bin/openssl")
    command = [openssl, "req", "-x509", "-newkey", "rsa:2048", "-noenc", "-days", "1",
               "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
               "-keyout", key, "-out", cert, "-quiet"]
    log("LOCAL CERT", command, hashlib.sha256(openssl.read_bytes()).hexdigest())
    subprocess.run(command, cwd=base, timeout=15, check=True)
    log("LOCAL CERT SHA256", hashlib.sha256(cert.read_bytes()).hexdigest())
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    with http.server.HTTPServer(("127.0.0.1", 0), Issuer) as peer:
        peer.socket = context.wrap_socket(peer.socket, server_side=True)
        peer.flag = base / "signal"
        peer.requests = []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            yield peer, dict(SSL_CERT_FILE=str(cert), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        finally:
            peer.shutdown()
            thread.join(timeout=5)
            assert not thread.is_alive()


def command(base, peer, tls):
    binary = home / ("oauth-" + os.environ["Q23_C"])
    log("C PROBE", binary, hashlib.sha256(binary.read_bytes()).hexdigest())

    class Isolated(grants.Fixture):
        def command(self, args, identity):
            if args[0] != "probe":
                return super().command(args, identity)
            _, mode, generation, account = args
            return [binary, self.root, str(peer.server_port), mode, str(generation), "a", account]

    with closing(Isolated(base)) as f:
        f.env.update(tls)
        modes = ("missing", "retry", "manual", "ok", "rotate")
        accounts = {mode: str(uuid.uuid4()) for mode in modes}
        with f.writer() as (_, db):
            grants.chats(db)
            for mode, key in accounts.items():
                endpoint = "https://127.0.0.1:%d/%s" % (peer.server_port, mode)
                assert grants.sdk.dc_remote_account_record(db, key.encode(), b"a", b"PRIVATE-label",
                                                           endpoint.encode(), int(time.time()) + 3600)
        for mode, key in accounts.items():
            signed = ("--revision", 0, "grant-revoke-account", "a", key)
            f.call(*signed, code=64, body=b"revoke\n")
            f.review(*signed, word="no", code=1)
            assert f.call("grant-attempts", "a", key)["attempts"] == []
            before = len(peer.requests)
            # 唯一到达凭据读取的命令宿主只链接测试内存适配器。
            accepted = mode in ("ok", "rotate")
            result = f.review("probe", mode, 0, key, word="revoke", code=0 if accepted else 1)
            assert result["fixtureRead"] == (2 if accepted else 1)
            assert result["fixtureClear"] == (1 if mode == "ok" else 0)
            after = f.call("grant-attempts", "a", key)
            if mode == "missing":
                assert after["localActive"] and not after["attempts"] and len(peer.requests) == before
                continue
            assert peer.requests[before:] == [mode]
            expected = {"retry": "retry", "manual": "needs_user"}.get(mode, "revoked")
            assert after["state"] == expected and after["generation"] == 1 and not after["localActive"]
            assert after["remoteConfirmed"] == accepted
            attempt, = after["attempts"]
            assert attempt["state"] == expected and attempt["generation"] == 1
            f.call(*signed, code=1)
            if accepted:
                assert result["credentialCleared"] == (mode == "ok") and not result["localOnly"]
            else:
                stopped = f.review("--revision", 1, "grant-stop-local", "a", key, word="stop")
                assert stopped["generation"] == 2 and stopped["localOnly"] and not stopped["remoteConfirmed"]
                assert [a["state"] for a in stopped["attempts"]] == ["needs_user", expected]
            assert peer.requests[before:] == [mode]
        with f.writer():
            pass
        for mode, key in accounts.items():
            audit = f.call("grant-attempts", "a", key)
            assert audit["generation"] == {"missing": 0, "retry": 2, "manual": 2, "ok": 1, "rotate": 1}[mode]
        log("PASS B11 re-open, local stop distinct, stale rejected, no retry, simulated key change", peer.requests)


def gui(base, peer, tls):
    root = base / "profiles"
    root.mkdir(mode=0o700)
    (base / "work").mkdir(mode=0o700)
    controls.invoke(root, "--identity", "local", "--json", "identity-init")
    catalog = grants.sdk.dc_identity_open(os.fsencode(root))
    writer = grants.sdk.dc_open(os.fsencode(root))
    assert writer and catalog and grants.sdk.dc_bind_identity(writer, b"local")
    try:
        grants.chats(writer)
    finally:
        grants.sdk.dc_close(writer)
        grants.sdk.dc_identity_close(catalog)
    env = {k: os.environ[k] for k in ("HOME", "TMPDIR", "CFFIXED_USER_HOME", "PATH", "XDG_DATA_HOME",
                                      "XDG_CONFIG_HOME", "XDG_CACHE_HOME")}
    env.update(tls)
    if sys.argv[3] == "speech":
        with closing(grants.fixture_connect(root / "conversations.sqlite")) as db:
            with db:
                grants.lease(db, "q23-synthetic-speech", "a", "needs_user", "macos-tcc")
                db.execute("UPDATE capability_leases SET resource='speech' WHERE id='q23-synthetic-speech'")
                assert db.execute("SELECT resource FROM capability_leases").fetchall() == [("speech",)]
            for rev in ("0", "1"):
                if rev == "1":
                    swift("speech", base, root, peer.server_port, env=env)
                row = controls.invoke(root, "--identity", "local", "--json", "grant-platform-show",
                                      "a", "q23-synthetic-speech")
                assert row["generation"] == int(rev) and row["state"] == "needs_user"
                assert not row["localActive"] and row["manage"] == "System Settings > Privacy & Security"
                assert row["protocol"] == "macos-tcc" and "remoteConfirmed" not in row
                assert not peer.requests
            log("PASS B11 synthetic speech before/after", row)
        return
    swift(sys.argv[3], base, root, peer.server_port, env=env)
    assert peer.requests == {"accounts": ["retry", "manual", "ok"], "batch": ["batch"],
                             "rotation": ["rotate"], "locked": ["locked"], "rollback": []}[sys.argv[3]], peer.requests
    rows = controls.invoke(root, "--identity", "local", "--json", "grant-platform", "@all")["leases"]
    if sys.argv[3] == "rollback":
        assert not rows and not peer.requests
        with closing(grants.fixture_connect(root / "conversations.sqlite")) as db, db:
            for table in ("remote_grant_endpoints", "capability_leases", "capability_revoke_attempts"):
                assert db.execute("SELECT count(*) FROM " + table).fetchone() == (0,)
        log("PASS B11 rollback, no account, endpoint, attempt or dispatch")
        return
    assert len(rows) >= 1
    for row in rows:
        audit = controls.invoke(root, "--identity", "local", "--json", "grant-attempts", row["chat"], row["id"])
        assert audit["attempts"] == grants.data(grants.sdk.dc_read_identity_view(os.fsencode(root), b"local",
            grants.encode(dict(op="grants.platform.attempts", id=row["id"]))))
    log("PASS B11 CLI read after Swift", len(rows), peer.requests)


if __name__ == "__main__":
    before = identity()
    log("BEGIN", sys.argv, before, hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
    with tempfile.TemporaryDirectory(prefix="tls") as tmp, trace():
        base = Path(tmp).resolve()
        with issuer(base) as (peer, tls):
            if sys.argv[3] == "command":
                command(base, peer, tls)
            else:
                assert sys.argv[3] in ("accounts", "rotation", "batch", "speech", "locked", "rollback")
                gui(base, peer, tls)
    assert before == identity()
    log("END", before)
