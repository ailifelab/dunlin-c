"""以真实注册表、隔离合成槽和回环主机交替模拟两个桌面宿主。"""
from contextlib import contextmanager
import http.server
import os
from pathlib import Path
import pty
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import P, S, I, cli, data, encode, invoke, sdk, take
from cli_desktop_credentials import Local, key, safe, terminal
from cli_desktop_models import terminal as edit

sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
tmp = Path(__file__).resolve().parents[1] / ".tmp/q22-secrets"
assert Path(cli) == tmp / "bin/dunlin-vault-fixture"
assert Path(os.environ["TMPDIR"]).resolve() == tmp / "tmp"
assert Path(os.environ["HOME"]).resolve() == tmp / "home"
failures = []
window_ref = "63513ACE-B819-4755-8747-123456ABCDEF"


class Server(Local):
    def do_GET(self):
        self.server.catalog.append((self.path, self.headers.get("Authorization") == self.server.expected))
        body = encode({"data": [{"id": "wire"}, {"id": "replacement"}]})
        self.send_response(self.server.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


@contextmanager
def writer(root):
    handle = sdk.dc_open(os.fsencode(root))
    assert handle
    try:
        yield handle
    finally:
        sdk.dc_close(handle)


def current(root):
    return data(sdk.dc_read_view(os.fsencode(root), encode(dict(op="config.list"))))


def submit(root, config):
    with writer(root) as store:
        return take(sdk.dc_workspace_request(store, encode(dict(op="config.save",
                    **{k: config[k] for k in ("providers", "models", "revision")}))))


def call(root, rev, *args, code=0, fault=""):
    os.environ["DUNLIN_TEST_VAULT_FAULT"] = fault
    result = invoke(root, "--json", "--identity", "local", "--revision", str(rev), *args, code=code)
    safe(encode(result))
    assert b"untrusted-text" not in encode(result) and window_ref.encode() not in encode(result)
    return result


def check(condition, message):
    if not condition:
        failures.append(message)
    print(("PASS " if condition else "FAIL ") + message, flush=True)


@contextmanager
def sample(server, create=True):
    with tempfile.TemporaryDirectory(dir=tmp / "tmp") as d:
        base = Path(d)
        root = base / "profiles"
        root.mkdir(mode=0o700)
        (base / "slots").mkdir(mode=0o700)
        os.environ.update(HOME=d, CFFIXED_USER_HOME=d, XDG_CONFIG_HOME=d, XDG_DATA_HOME=d, XDG_CACHE_HOME=d,
                          DUNLIN_TEST_VAULT_ROOT=d, DUNLIN_TEST_VAULT_FAULT="")
        server.calls = []
        server.catalog = []
        server.expected = "Bearer " + key(1)
        server.status = 200
        server.url = "http://127.0.0.1:%d/v1" % server.server_port
        if create:
            invoke(root, "--json", "--identity", "local", "identity-init")
            terminal(root, 0, ["provider-connect", "p", "合成", "chat", server.url], key(1))
            call(root, 1, "model-add", "p", "m", "wire", "模型", "256")
            assert not server.calls and not server.catalog
        yield root
        for path in base.rglob("*"):
            if path.is_file():
                assert b"synthetic-private-" not in path.read_bytes()


def slots(root):
    return {f.name for f in (root.parent / "slots").iterdir()}


def shared(state):
    provider, model = state["providers"][0], state["models"][0]
    for field in ("credentialID", "credentialRevision", "authentication"):
        assert model[field] == provider[field]
    return provider["credentialID"]


def leases(server):
    for owner in (None, b"other"):
        with sample(server, False) as root:
            catalog = sdk.dc_identity_open(os.fsencode(root))
            assert catalog
            sdk.dc_identity_close(catalog)
            with writer(root) as handle:
                if owner:
                    assert sdk.dc_bind_identity(handle, owner)
            provider = dict(id="p", name="本地", endpoint=server.url, protocolName="chat", authentication="none")
            assert submit(root, dict(revision=0, providers=[provider], models=[]))["ok"]
            server.expected = None
            call(root, 1, "provider-check", "p", code=69)
            master, slave = pty.openpty()
            try:
                command = [cli, "--desktop-data", str(root), "--identity", "local", "--json", "--revision", "1",
                           "provider-key", "p"]
                result = subprocess.run(command, cwd=root.parent, stdin=slave, stderr=slave,
                                        stdout=subprocess.PIPE, timeout=8)
                safe(result.stdout)
                assert result.returncode == 69 and not slots(root)
            finally:
                os.close(master)
                os.close(slave)
            result = subprocess.run([cli, "--desktop-data", str(root), "--identity", "local", "--json",
                                     "account-status", "kimi"], cwd=root.parent, stdin=subprocess.DEVNULL,
                                    capture_output=True, timeout=12)
            safe(result.stdout + result.stderr)
            check(result.returncode == 69, "account-status denies %s owner" % ("other" if owner else "unbound"))
            for action in ("provider-test", "discover"):
                cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", "--revision", "1",
                       action, "p"] + (["wire"] if action == "provider-test" else [])
                result = subprocess.run(cmd, cwd=root.parent, stdin=subprocess.DEVNULL, capture_output=True, timeout=12)
                safe(result.stdout + result.stderr)
                seen = server.calls if action == "provider-test" else server.catalog
                check(result.returncode == 69 and not seen, "%s owner=%s denied before HTTP (exit=%d, count=%d)" %
                      (action, "other" if owner else "unbound", result.returncode, len(seen)))


def versions(server):
    for auth in ("bearer", "auto"):
        with sample(server) as root:
            state = current(root)
            ref = shared(state)
            for item in state["providers"] + state["models"]:
                item.update(authentication=auth, credentialRevision=0)
            assert submit(root, state)["ok"]
            for command in ("provider-test", "provider-check"):
                args = ["wire"] if command == "provider-test" else []
                result = subprocess.run([cli, "--desktop-data", str(root), "--identity", "local", "--json",
                                         "--revision", "3", command, "p", *args], cwd=root.parent,
                                        stdin=subprocess.DEVNULL, capture_output=True, timeout=12)
                safe(result.stdout + result.stderr)
                check(result.returncode == 1 and b"version missing" in result.stdout and not server.calls,
                      "%s %s explicit reference without version, no request" % (auth, command))
                assert slots(root) == {ref} and shared(current(root)) == ref


def commit_faults(server):
    for fault in ("stale", "stale-lost", "write-ack", "foreign", "retained"):
        with sample(server) as root:
            original = current(root)
            before = shared(original)
            response = terminal(root, 2, ["provider-key", "p"], key(2), expected=0 if fault == "retained" else 1,
                                fault=fault)
            saved = current(root)
            active = shared(saved)
            if fault.startswith("stale"):
                assert saved["revision"] == 3 and active != before
                check(active in slots(root) and before in slots(root) and "unknown" in response["text"],
                      fault + " committed key survives conflicting readback, previous key retained")
                if active in slots(root):
                    server.expected = "Bearer " + key(2)
                    call(root, 3, "provider-test", "p", "wire")
                    assert server.calls == [("wire", True)]
            elif fault == "write-ack":
                assert original == saved
                check(slots(root) == {before}, fault + " ambiguous vault write leaves no abandoned slot")
            elif fault == "foreign":
                assert original == saved
                other, = slots(root) - {before}
                check(before in slots(root) and (root.parent / "slots" / other).read_bytes() == b"2",
                      "unexpected vault content is never deleted or published")
            else:
                assert active != before and slots(root) == {before, active}
                check(response.get("previousKeyRetained") is True, fault + " unverified removal reported to caller")


def probes(server):
    with sample(server) as root:
        state = current(root)
        ref = shared(state)
        slot = root.parent / "slots" / ref
        for fault, marker in [("locked", "unlock"), ("invalid", "invalid"), ("missing", "missing")]:
            if fault == "missing":
                slot.rename(slot.with_suffix(".parked"))
            for cmd in (["provider-check", "p"], ["provider-test", "p", "wire"]):
                response = call(root, 2, *cmd, code=1, fault=fault)
                check(marker in response["text"].lower() and
                      (fault != "locked" or "sign-in" not in response["text"].lower()),
                      "%s %s hint" % (cmd[0], fault))
            if fault == "missing":
                slot.with_suffix(".parked").rename(slot)
            assert not server.calls and not server.catalog and current(root) == state
        assert call(root, 2, "provider-check", "p")["credential"] == "available"
        for status, marker in [(401, "rejected"), (403, "permission"), (429, "retry"),
                               (408, "retry"), (500, "retry"), (503, "retry")]:
            server.status = status
            response = call(root, 2, "provider-test", "p", "wire", code=1)
            text = response["text"].lower()
            check(marker in text and (str(status) in text or (status >= 500 and "5xx" in text))
                  and "retained" in text, "HTTP %d actionable hint and retention" % status)
            assert all(current(root)[k] == state[k] for k in ("revision", "providers", "models"))
            assert server.calls[-1] == ("wire", True) and slots(root) == {ref}
        server.status = 200
        assert call(root, 2, "provider-test", "p", "wire")["status"] == "passed"
        check(all(auth for _, auth in server.calls), "same saved credential after recovery")


def usage(server):
    # 目录配置仍经原白名单。只有编译期已替换查询调用的专属宿主可以执行本组。
    nm = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/nm"
    imports = subprocess.check_output([nm, "-gu", tmp / "desktop_owner.o"])
    assert b"_q22_fixture_usage" in imports and b"_dc_provider_usage_query" not in imports
    assert b"_q22_fixture_usage" in subprocess.check_output([nm, "-gU", cli])
    with sample(server) as root:
        state = current(root)
        for item in state["providers"] + state["models"]:
            item.update(endpoint="https://api.deepseek.com/v1")
        assert submit(root, state)["ok"]
        saved = current(root)
        for fault, hint in [("denied", "permission"), ("limited", "retry"), ("transport", "network"),
                            ("no-windows", "window"), ("unknown", "unavailable")]:
            text = call(root, 3, "provider-usage", "p", code=1, fault=fault)["text"]
            check(hint in text and "retained" in text, "usage " + fault + " hint")
            assert current(root) == saved and not server.catalog and not server.calls


def handover(server):
    with sample(server) as root:
        first = current(root)
        reference = shared(first)
        assert call(root, 2, "discover", "p")["ok"]
        assert server.catalog == [("/v1/models", True)] and not server.calls
        call(root, 2, "provider-rename", "p", "改名")
        edit(root, 3, "model-update", "m", "model", "replacement", answer=b"yes\n")
        after = current(root)
        assert after["revision"] == 4 and after["models"][0]["model"] == "replacement"
        assert shared(after) == reference and slots(root) == {reference}
        assert not submit(root, first)["ok"] and current(root) == after

        def gui_save():
            snapshot = current(root)
            snapshot["providers"][0].update(name="GUI", testModel="replacement")
            assert submit(root, snapshot)["ok"]

        terminal(root, 4, ["provider-key", "p"], key(2), 69, change=gui_save)
        gui = current(root)
        assert gui["revision"] == 5 and gui["providers"][0]["name"] == "GUI"
        assert shared(gui) == reference and slots(root) == {reference}
        assert not server.calls
        call(root, 5, "provider-test", "p")
        assert server.calls == [("replacement", True)]
        terminal(root, 5, ["provider-key", "p"], key(2))
        assert not submit(root, gui)["ok"]
        now = current(root)
        assert now["revision"] == 6 and shared(now) != reference and slots(root) == {shared(now)}
        server.expected = "Bearer " + key(2)
        assert call(root, 6, "discover", "p")["ok"]
        assert server.catalog == [("/v1/models", True), ("/v1/models", True)]
        call(root, 6, "provider-test", "p")
        assert server.calls == [("replacement", True)] * 2
        check(True, "SDK/CLI interleaving, rename, replacement, conflicts, saved model GET and explicit POST")


def window_slots(server):
    with sample(server) as root:
        # 由桌面 SDK 提交窗口式引用，随后所有编辑和测试都走真正的命令入口。
        state = current(root)
        (root.parent / "slots" / window_ref).touch(mode=0o600)
        for item in state["providers"] + state["models"]:
            item.update(credentialID=window_ref, credentialRevision=7)
        state["providers"][0]["testModel"] = "replacement"
        assert submit(root, state)["ok"]
        original = slots(root)
        call(root, 3, "provider-rename", "p", "窗口改名", fault="no-reads")
        edit(root, 4, "provider-update", "p", "routeID", "alias", "endpoint", server.url+"/moved", answer=b"yes\n")
        edit(root, 5, "model-update", "m", "model", "replacement", answer=b"yes\n")
        call(root, 6, "model-add", "p", "m2", "second", "备用", "256", fault="no-reads")
        assert not server.calls and not server.catalog and slots(root) == original
        state = current(root)
        assert shared(state) == window_ref and state["providers"][0]["credentialRevision"] == 7
        assert state["models"][1]["credentialID"] == window_ref
        server.expected = "Bearer " + key(2)
        assert call(root, 7, "provider-check", "p")["credential"] == "available"
        assert call(root, 7, "discover", "p")["ok"]
        call(root, 7, "provider-test", "p")
        assert server.catalog == [("/v1/moved/models", True)] and server.calls == [("replacement", True)]
        terminal(root, 7, ["provider-key", "p"], key(3))
        now = current(root)
        replacement = shared(now)
        assert replacement != window_ref and slots(root) == original | {replacement}
        assert all(item["credentialID"] == replacement and item["credentialRevision"] == 8
                   for item in now["models"] + now["providers"])
        server.expected = "Bearer " + key(3)
        call(root, 8, "provider-test", "p")
        assert server.calls == [("replacement", True)] * 2
        check(True, "GUI UUID slot retained across edits, two linked models rotate only on explicit key change")


def standalone(server):
    with sample(server) as root:
        before = current(root)
        original = shared(before)
        copied = dict(before["models"][0], id="solo", name="独立")
        del copied["providerID"]
        before["models"].append(copied)
        assert submit(root, before)["ok"]
        call(root, 3, "discover", "model:m", code=69, fault="no-reads")
        call(root, 3, "discover", "model:solo", code=69, fault="no-reads")
        assert not server.catalog
        terminal(root, 3, ["model-key", "solo"], key(2))
        after = current(root)
        new = after["models"][1]["credentialID"]
        assert new != original and shared(after) == original and slots(root) == {original, new}
        server.expected = "Bearer " + key(2)
        assert call(root, 4, "discover", "model:solo")["ok"]
        edit(root, 4, "model-update", "solo", "model", "second", answer=b"yes\n")
        assert current(root)["models"][1]["credentialID"] == new
        assert call(root, 5, "discover", "model:solo")["ok"]
        server.expected = "Bearer " + key(1)
        assert call(root, 5, "discover", "p")["ok"]
        assert server.catalog == [("/v1/models", True)] * 3 and not server.calls
        check(True, "standalone discovery refuses linked and shared slots, key rotation isolates both routes")


with http.server.HTTPServer(("127.0.0.1", 0), Server) as peer:
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    try:
        for case in (usage, standalone, leases, versions, commit_faults, probes, handover, window_slots):
            case(peer)
    finally:
        peer.shutdown()
        worker.join()
print("FAILED", len(failures)) if failures else print("All lifecycle checks passed")
sys.exit(bool(failures))
