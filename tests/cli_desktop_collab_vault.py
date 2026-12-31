"""仅在专用合成钥匙串二进制中验证模型密钥解析、拒绝和执行。"""
import os
from pathlib import Path
import pty
import runpy
import select
import subprocess
import sys
import tempfile
import termios

cli = Path(sys.argv[1]).resolve(strict=True)
assert cli.name == "dunlin-vault-fixture" and cli.parent.parent.name == "q21-collab"
links = (cli.parent / "fixture-commands.jsonl").read_text()
assert "-Dcli_desktop_owner_macos_credential=fixture_credential" in links
assert "-Dcli_model_vault_save=fixture_save" in links and "-Ddc_workspace_request" not in links
common = runpy.run_path(str(Path(__file__).with_name("cli_desktop_collab.py")))


def bind(s, key):
    master, slave = pty.openpty()
    args = ["--revision", "1", "model-key", "m"]
    child = None
    try:
        original = termios.tcgetattr(slave)
        child = subprocess.Popen(s.argv + args, cwd=s.base, stdin=slave, stderr=slave, stdout=subprocess.PIPE)
        screen = bytearray()
        while b"hidden, Enter to save" not in screen:
            assert select.select([master], [], [], 5)[0] and len(screen) < 8192
            screen.extend(os.read(master, 4096))
        assert b"127.0.0.1" in screen and not termios.tcgetattr(slave)[3] & termios.ECHO
        os.write(master, key.encode() + b"\n")
        out = child.communicate(timeout=10)[0]
        while select.select([master], [], [], 0)[0]:
            screen.extend(os.read(master, 4096))
        assert key.encode() not in screen and termios.tcgetattr(slave) == original
        result = s.check(args, child, out, b"", 0)
        assert result["stored"] and result["revision"] == 2
    finally:
        if child and child.poll() is None:
            child.kill()
            child.wait()
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="q21-vault-") as tmp, common["peer"]() as server:
        base = Path(tmp)
        common["isolate"](base)
        (base / "slots").mkdir(mode=0o700)
        os.environ.update(DUNLIN_TEST_VAULT_ROOT=tmp, DUNLIN_TEST_VAULT_FAULT="")
        store = common["Store"](base, server.server_port)
        marker = "synthetic-private-1"
        bind(store, marker)
        server.authorization = "Bearer " + marker
        store.enqueue("agent-create", "saved", "project", "m", revision=2, body="with-saved-key")
        go = ("--revision", "2", "agent-run")
        os.environ["DUNLIN_TEST_VAULT_FAULT"] = "locked"
        store.tty(*go, "saved", code=1)
        assert not server.calls and store.call("agent-show", "saved")["job"]["state"] == "queued"
        os.environ["DUNLIN_TEST_VAULT_FAULT"] = ""
        assert store.tty(*go, "saved")["jobs"][0]["state"] == "succeeded"
        assert len(server.calls) == 1 and common["users"](server.calls[-1]) == ["with-saved-key"]
        store.enqueue("agent-create", "rejected", "project", "m", revision=2, body="credential-rejected")
        store.tty(*go, "rejected", code=1)
        assert len(server.calls) == 2 and store.call("agent-show", "rejected")["job"]["state"] == "failed"
        assert not store.call("agent-pending")["jobs"]
        assert all(marker.encode() not in f.read_bytes() for f in store.root.rglob("*") if f.is_file())
        print("PASS synthetic vault, locked before network, saved bearer sent once, HTTP 401 refused, no output or stored secret")
