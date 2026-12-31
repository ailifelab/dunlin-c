"""复用拒绝式终端夹具，在 owner 重开后执行新的固定会话读写，核对真实落盘及授权次数。"""
from pathlib import Path
import hashlib
import http.server
import json
import os
import sys
import tempfile
import threading
import time

tests = Path(__file__).resolve().parent
sys.path.insert(0, str(tests))
assert sys.platform == "darwin" and len(sys.argv) == 3
for arg in sys.argv[1:]:
    binary = Path(arg).resolve(strict=True)
    assert b"/tmp/.dunlin-workspaces-%ju" not in binary.read_bytes()
    print(hashlib.sha256(binary.read_bytes()).hexdigest(), binary.name, flush=True)

from cli_desktop_saved_permissions import Peer, exercise, running_owner, invoke


def reopened(base, peer):
    root, work = base / "profiles", base / "work"

    def call(*args):
        return invoke(root, "--identity", "local", "--json", *args)

    def done(task):
        end = time.monotonic() + 15
        while time.monotonic() < end:
            row = call("status", task)["data"]
            if row["state"] == "completed":
                return
            assert row["state"] in ("queued", "running", "waiting_credential"), row["state"]
            time.sleep(0.05)
        raise AssertionError("fixture timeout")

    for entry in ("agent", "full-access"):
        def history():
            return call("grant-list", entry, "history", "tool=write_file")["grants"]

        with running_owner(base, root):
            assert call("permissions", entry)["mode"] == entry
            before = history()
            assert len(before) == 2, before
            name = "cold-" + entry + ".txt"
            requested = []
            for tool, item in (("read_file", "policy-" + entry + ".txt"), ("write_file", name), ("read_file", name)):
                key = "cold-" + entry + "-" + str(len(requested))
                args = ("--chat-permissions", "followup", entry, key, tool + " " + item, "ask")
                task = call(*args)["data"]["id"]
                done(task)
                count = len(peer.calls)
                assert call(*args)["data"]["id"] == task and len(peer.calls) == count
                requested.append((args, task))
            assert (work / name).read_text() == "test-owned"
            after = history()
            assert len(after) == len(before) + 1, after
            assert len({row["id"] for row in after}) == len(after)
            fresh, = [row for row in after if row["id"] not in {old["id"] for old in before}]
            assert fresh["allowed"] and fresh["status"] == "expired" and not fresh["active"], fresh
            assert fresh["executionStatus"] == "completed", fresh
            assert fresh["riskClass"] == "workspace-write" and fresh["rule"] == "workspace-nofollow-parent", fresh
            assert fresh["policySource"] == ("host_policy" if entry == "agent" else "host_envelope"), fresh
            assert not any(t in json.dumps(after) for t in ("test-owned", ".txt", "expected_sha256", "arguments"))
            if entry == "agent":
                assert fresh.get("via") == "host_policy", fresh
            print("PASS", entry, "cold read/write/read, single new expired grant", fresh, flush=True)
        count = len(peer.calls)
        with running_owner(base, root):
            for args, task in requested:
                assert call(*args)["data"]["id"] == task
                done(task)
            assert history() == after and len(peer.calls) == count
            print("PASS", entry, "restart and exact replay, no new model call or grant", flush=True)


with tempfile.TemporaryDirectory(prefix="q22-a-") as temp:
    base = Path(temp).resolve()
    os.environ.update(HOME=temp, CFFIXED_USER_HOME=temp, XDG_DATA_HOME=temp, XDG_CONFIG_HOME=temp, XDG_CACHE_HOME=temp,
                      no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    with http.server.HTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.calls = []
        runner = threading.Thread(target=peer.serve_forever, daemon=True)
        runner.start()
        try:
            exercise(base, peer)
            reopened(base, peer)
        finally:
            peer.shutdown()
            runner.join()
