"""Current 25+3 path. For the old failed checkpoint use macos_exec_batch_resume
with --seed-library pointing at the pre-a32f16e host.
"""
import ctypes as C
from http.server import ThreadingHTTPServer
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite as sqlite3
from macos_agent_batch_boundaries import saved, tool_pairs
from macos_exec_batch_resume import ANSWER, CHAT, PROMPT, READS, WRITE, Peer, observe, open_sdk, wire


def stored(root):
    state, records = saved(root, CHAT, sqlite3)
    messages = state["messages"]
    assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT]
    pairs = tool_pairs(messages)
    assert [(key, value) for key, _, value in records] == pairs
    assert [key for key, stage, _ in records if stage == "not_executed"] == [
        "invalid-0", "invalid-1", "invalid-2"]
    assert all(stage in ("committed", "not_executed") for _, stage, _ in records)
    return pairs


class Direct(ThreadingHTTPServer):
    # This host continues immediately. Observe the committed prefix before
    # returning the fifth response, independently of the model request.
    @property
    def prefix(self):
        if not hasattr(self, "checkpoint"):
            assert len(self.requests) == 5
            self.checkpoint = stored(self.root)
            assert len(self.checkpoint) == 28
            assert all(text.startswith("Invalid arguments. exec.executable must be an absolute path.")
                       for _, text in self.checkpoint[-3:])
        return self.checkpoint


def run(library, root, peer):
    peer.root, peer.requests, peer.errors = root, [], []
    sdk = open_sdk(library)
    work, state = root / "work", root / "state"
    state.mkdir(mode=0o700)
    (work / "public").mkdir(parents=True)
    for path, body in READS.items():
        (work / path).write_text(body)
    config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", protocol="chat",
                       model="fixture", desktop_auth="none", desktop_tools="ask", max_rounds=8, stream=False))
    approvals, starts = [], []
    hooks = observe(approvals, starts, seed=True)
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    try:
        assert sdk.lib.dc_add_chat(store, CHAT, b"Owned Node case", os.fsencode(work))
        result = sdk.take(sdk.lib.dc_run_with_secret(store, CHAT, config, PROMPT.encode(), C.byref(hooks), b""))
        assert not peer.errors, peer.errors
        assert len(peer.requests) == 6 and (result["status"], result["text"]) == ("completed", ANSWER), result
        assert starts == ["first-write", *(f"read-{i}" for i in range(24)), "validation-read"], starts
        assert approvals == [("write_file", WRITE)]
    finally:
        sdk.lib.dc_close(store)
    pairs = stored(root)
    assert pairs[:28] == peer.prefix and pairs == tool_pairs(peer.requests[-1]["messages"])
    assert (work / WRITE["path"]).read_text() == WRITE["text"]
    print("PASS 25 committed + 3 not executed, one follow-up read, six requests, one approved fixture write")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    with tempfile.TemporaryDirectory() as tmp, Direct(("127.0.0.1", 0), Peer) as server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            run(sys.argv[1], Path(tmp), server)
        finally:
            server.shutdown()
            thread.join()
