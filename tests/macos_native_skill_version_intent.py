"""Check that switching an installed Skill version preserves its enable intent."""
import argparse
from contextlib import closing, contextmanager
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import sqlite3
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
import time

from desktop_catalog_bundle_fixture import create_artifact, signed, signer
from desktop_skill_draft_management import SDK, wire


CHAT = "owned-skill-choice"
ACTIVE = "owned-pending"
DISABLED = "owned-disabled"
EXACT_DEPENDENCY = "owned-base"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        observed = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(observed)
        reply = wire(dict(choices=[dict(index=0, finish_reason="stop", message=dict(
            role="assistant", content="Owned Skill version fixture completed."))]))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


class ArchivePeer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        archive = self.server.archives.get(self.path)
        if archive is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(archive)))
        self.end_headers()
        self.wfile.write(archive)


def seed(sdk, root, port, artifact_peer):
    catalog = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert catalog
    try:
        entries = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert entries["ok"]
        state, = (Path(row["directory"]).resolve() for row in entries["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(catalog)
    assert state.is_relative_to(root / "data")

    def bind(store, package, mode):
        sdk.get(store, "skills.bind", scope="global", scopeID="", source="catalog:owned",
                package=package, version="1.0.0", mode=mode)

    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    try:
        assert sdk.lib.dc_add_chat(store, CHAT.encode(), b"Owned Skill choice", os.fsencode(root / "work"))
        config = dict(id="owned", name="Owned loopback", model="owned",
                      protocolName="chat", endpoint=f"http://127.0.0.1:{port}/v1",
                      authentication="none", maxOutput=256)
        sdk.get(store, "config.save", revision=0, providers=[], models=[config])
        sdk.get(store, "chats.update", id=CHAT, field="model", value="owned")

        endpoint = f"https://127.0.0.1:{artifact_peer.server_port}"
        base, base_archive = create_artifact(endpoint, EXACT_DEPENDENCY)
        entries, archives = [base], [(EXACT_DEPENDENCY, "1.0.0", base_archive)]
        for package in (ACTIVE, DISABLED):
            dependencies = [dict(packageId=EXACT_DEPENDENCY, version="1.0.0")] if package == ACTIVE else []
            old, archive = create_artifact(endpoint, package, dependencies)
            new, replacement = create_artifact(endpoint, package, version="2.0.0", leaf=package + "-v2")
            old["versions"].extend(new["versions"])
            entries.append(old)
            archives.extend(((package, "1.0.0", archive), (package, "2.0.0", replacement)))
        sdk.get(store, "catalog.add", id="owned", url=endpoint, publicKey=signer.public, title="Owned fixture")
        sdk.get(store, "catalog.verify", id="owned", envelope=signed(1, entries))
        artifact_peer.archives = {"/" + package: archive for package, version, archive in archives
                                  if version == "1.0.0"}
        target = dict(source="owned", package=ACTIVE, version="1.0.0")
        review = sdk.get(store, "catalog.planInstall", **target)
        sdk.get(store, "catalog.installPlan", planDigest=review["planDigest"], **target)
        for package, version, archive in archives:
            if (package, version) not in ((ACTIVE, "1.0.0"), (EXACT_DEPENDENCY, "1.0.0")):
                sdk.get(store, "catalog.install", source="owned", package=package, version=version,
                        archive=archive.decode())
        bind(store, ACTIVE, "enable")
        bind(store, DISABLED, "disable")
        rows = {row["package"]: row for row in sdk.get(store, "skills.list", scope="global", scopeID="")}
        assert rows[ACTIVE]["scopeMode"] == "enable" and not rows[ACTIVE]["enabled"]
        assert rows[ACTIVE]["dependencyIssue"] == dict(package=EXACT_DEPENDENCY, version="1.0.0")
    finally:
        sdk.lib.dc_close(store)
    return state


@contextmanager
def open_app(app, ax, root, evidence):
    env = dict(HOME=str(root / "home"), CFFIXED_USER_HOME=str(root / "home"), TMPDIR=str(root / "tmp"),
               PATH="/usr/bin:/bin:/usr/sbin:/sbin", NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    for key in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"):
        env[key] = env[key.lower()] = "http://127.0.0.1:1"
    with (evidence / "app.log").open("w") as log, subprocess.Popen(
        [app, "--data-dir", root / "data"], env=env, stdout=log, stderr=log
    ) as app_process:
        try:
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline:
                assert app_process.poll() is None, app_process.returncode
                identity = subprocess.run(["/usr/bin/lsappinfo", "info", "-only", "bundleID",
                                           "-app", str(app_process.pid)], text=True, capture_output=True)
                if "org.dunlin.desktop" in identity.stdout:
                    break
                time.sleep(.12)
            else:
                raise AssertionError("owned fixture app did not register")

            def driver(*args):
                return subprocess.check_output([ax, str(app_process.pid), *args], text=True, timeout=8).strip()

            yield driver
        finally:
            if app_process.poll() is None:
                app_process.terminate()
                try:
                    app_process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    app_process.kill()
                    app_process.wait(timeout=8)


def change_versions(driver, state, evidence):
    def view(*markers):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            tree = driver("dump")
            if all(marker in tree for marker in markers):
                return tree
            time.sleep(.12)
        (evidence / "last.ax").write_text(tree + "\n")
        raise AssertionError(markers)

    def press(marker):
        view(marker)
        assert driver("press", marker) == "0", marker

    assert driver("front") == "0"
    press("settings.open")
    press("Skills")
    view("未满足依赖", EXACT_DEPENDENCY, f"skill.version.{ACTIVE}")
    for package in (ACTIVE, DISABLED):
        press(f"skill.version.{package}")
        press("skill.use.2.0.0")
        view("切换 Skills 版本？", "2.0.0")
        press("应用版本")
        deadline = time.monotonic() + 9
        while time.monotonic() < deadline:
            with closing(sqlite3.connect((state/"conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
                row = db.execute("SELECT version FROM skill_bindings WHERE source='catalog:owned' AND "
                                 "scope='global' AND package=?", (package,)).fetchone()
            if row == ("2.0.0",):
                break
            time.sleep(.12)
        else:
            raise AssertionError((package, row))
    (evidence / "after.ax").write_text(view(f"skill.version.{ACTIVE}") + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("ax", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    bundle = args.app.resolve(strict=True)
    app = bundle / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(str(app.with_name("Dunlin Copilot.debug.dylib")))
    args.evidence.mkdir()
    with TemporaryDirectory(prefix="owned-skill-version-", dir=args.evidence.parent) as temporary, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer, \
            ThreadingHTTPServer(("127.0.0.1", 0), ArchivePeer) as artifact_peer:
        root = Path(temporary).resolve()
        for name in ("home", "tmp", "data", "work"):
            (root / name).mkdir(mode=0o700)
        peer.requests = []
        certificate, key = root / "fixture.pem", root / "fixture.key"
        subprocess.run(["/usr/bin/openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
                        "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-keyout", key, "-out", certificate], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=True)
        os.environ["SSL_CERT_FILE"] = str(certificate)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)
        artifact_peer.socket = context.wrap_socket(artifact_peer.socket, server_side=True)
        workers = [Thread(target=server.serve_forever, daemon=True) for server in (peer, artifact_peer)]
        for worker in workers:
            worker.start()
        try:
            state = seed(sdk, root, peer.server_port, artifact_peer)
            with open_app(app, args.ax.resolve(strict=True), root, args.evidence) as driver:
                change_versions(driver, state, args.evidence)
            assert peer.requests == [], peer.requests
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                rows = {row["package"]: row for row in sdk.get(store, "skills.list", scope="global", scopeID="")}
                after = rows[ACTIVE]
                assert after["version"] == "2.0.0" and after.get("dependencyIssue") is None
                assert rows[DISABLED]["version"] == "2.0.0" and rows[DISABLED]["scopeMode"] == "disable"
                assert after["scopeMode"] == ("disable" if args.baseline else "enable")
                assert after["enabled"] is not args.baseline
                config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned",
                                   protocol="chat", stream=False, desktop_tools="noTools"))
                reply = sdk.take(sdk.lib.dc_run(store, CHAT.encode(), config, b"Owned Skill prompt.", None))
                assert reply["status"] == "completed", reply
                [request] = peer.requests
                system = "\n".join(row["content"] for row in request["messages"] if row["role"] == "system")
                assert f"Review owned {ACTIVE} 1.0.0." not in system
                assert f"Review owned {DISABLED}" not in system
                assert (f"Review owned {ACTIVE} 2.0.0." in system) is not args.baseline
                print("BASELINE deselected the requested Skill during version choice" if args.baseline else
                      "PASS native version choice kept enable intent and sent only the new requested version")
            finally:
                sdk.lib.dc_close(store)
        finally:
            peer.shutdown()
            artifact_peer.shutdown()
            for worker in workers:
                worker.join()


if __name__ == "__main__":
    main()
