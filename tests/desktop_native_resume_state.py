#!/usr/bin/env python3
"""Resume after losing an owned Desktop process with a committed native tool receipt."""
import argparse
from contextlib import closing
import ctypes as C
import http.server
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from protocol_e2e import OPAQUE, TEXT, response_payload
from desktop_fixture_sqlite import connect


PROOF = "_dunlin_native_resume_digest"
DETAIL = "当前回合的模型续接状态缺失或无效"
P = C.c_void_p
S = C.c_char_p


class Desktop:
    def __init__(self, library, state):
        self.lib = C.CDLL(str(library))
        signatures = [
            ("dc_open", [S], P), ("dc_close", [P], None), ("dc_add_chat", [P, S, S, S], C.c_int),
            ("dc_free", [P], None), ("dc_run_with_secret", [P, S, S, S, P, S], P),
            ("dc_retry_chat_turn_with_vault", [P, S, S, S, P, S, P], P),
            ("dc_messages", [P, S], P),
        ]
        for name, parameters, result in signatures:
            function = getattr(self.lib, name)
            function.argtypes, function.restype = parameters, result
        self.store = self.lib.dc_open(str(state).encode())
        assert self.store

    def close(self):
        self.lib.dc_close(self.store)

    def take(self, pointer):
        assert pointer
        try:
            return json.loads(C.string_at(pointer))
        finally:
            self.lib.dc_free(pointer)

    def run(self, cfg, question=None):
        return self.take(self.lib.dc_run_with_secret(self.store, b"chat", cfg, question, None, b""))


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        peer = self.server
        peer.requests.append(request)
        step = len(peer.requests)
        if step == 2 and not peer.retry:
            peer.at_receipt.set()
            peer.release.wait(20)
        status = 503 if step == 2 and peer.retry else 200
        body = b'{"error":{"message":"Owned fixture interruption"}}' if status != 200 else response_payload(
            peer.protocol, 1 if step == 1 else 2, False)
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


def inspect(state):
    with closing(connect(state / "conversations.sqlite")) as sql:
        saved = sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]
        receipts = sql.execute("SELECT call_id,stage,result FROM tool_records WHERE chat='chat'").fetchall()
    return json.loads(saved), receipts


def scenario(library, root, mode, baseline=False):
    state, work = root / "state", root / "work"
    state.mkdir(parents=True, mode=0o700)
    work.mkdir(mode=0o700)
    (work / "observed.txt").write_text(TEXT)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer:
        peer.requests, peer.retry = [], mode in ("retry", "legacy-retry-route")
        protocol = mode.removeprefix("intact-") if mode.startswith("intact-") else "responses"
        peer.protocol = protocol
        peer.at_receipt, peer.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        cfg = json.dumps(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                              protocol=protocol, stream=False, max_tokens=256,
                              desktop_tools="readOnly")).encode()
        try:
            with closing(Desktop(library, state)) as desktop:
                assert desktop.lib.dc_add_chat(desktop.store, b"chat", b"Owned native turn", str(work).encode())
                if peer.retry:
                    stopped = desktop.run(cfg, b"Read the owned file.")
                    assert stopped["status"] == "failed" and stopped["retryRun"], stopped
            if not peer.retry:
                child = subprocess.Popen([sys.executable, __file__, str(library), "--child", str(state), cfg.decode()],
                                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                try:
                    assert peer.at_receipt.wait(10), "owned child did not reach the committed receipt"
                finally:
                    if child.poll() is None:
                        child.kill()
                    stdout, stderr = child.communicate(timeout=5)
                    peer.release.set()
                assert child.returncode < 0 and not stderr and not stdout, (child.returncode, stdout, stderr)

            saved, receipts = inspect(state)
            assert bool(saved["active"]) == (not peer.retry)
            assert len(peer.requests) == 2 and OPAQUE in json.dumps(peer.requests[1])
            [(call, stage, raw)] = receipts
            assert call and stage == "committed" and json.loads(raw)["text"] == TEXT
            [proposal] = [row for row in saved["messages"] if row.get("tool_calls")]
            assert OPAQUE in json.dumps(proposal)
            if not baseline:
                assert len(proposal[PROOF]) == 64, proposal.keys()
            if mode in ("missing", "retry", "legacy-retry-route"):
                proposal.pop("_dunlin_provider")
                if mode == "legacy-retry-route":
                    proposal.pop(PROOF)
                    cfg = json.dumps(dict(json.loads(cfg), protocol="chat")).encode()
            elif mode == "changed":
                capsule = proposal["_dunlin_provider"]
                for item in capsule["output"]:
                    if "encrypted_content" in item:
                        item["encrypted_content"] = "owned-altered-capsule"
            elif mode == "incompatible":
                proposal["_dunlin_provider"]["protocol"] = "anthropic"
            elif mode == "legacy":
                proposal.pop(PROOF)
            if not mode.startswith("intact"):
                with closing(connect(state / "conversations.sqlite")) as sql, sql:
                    sql.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(saved),))

            with closing(Desktop(library, state)) as desktop:
                result = (desktop.take(desktop.lib.dc_retry_chat_turn_with_vault(
                    desktop.store, b"chat", cfg, stopped["retryRun"].encode(), None, b"", None))
                    if peer.retry else desktop.run(cfg))
                shown = desktop.take(desktop.lib.dc_messages(desktop.store, b"chat"))
            current, final_receipts = inspect(state)
            assert final_receipts == receipts
            assert OPAQUE not in json.dumps(shown) and PROOF not in json.dumps(shown)
            print(f"{mode}: status={result['status']}, total_requests={len(peer.requests)}, "
                  f"same_checkpoint={current == saved}, exact_receipts=True", flush=True)
            if baseline:
                assert result["status"] == "completed" and len(peer.requests) == 3
                assert OPAQUE not in json.dumps(peer.requests[-1])
            elif mode in ("missing", "changed", "incompatible", "retry", "legacy-retry-route"):
                assert result["status"] == "failed" and DETAIL in result["text"], result
                assert len(peer.requests) == 2 and current == saved
            else:
                assert result["status"] == "completed" and len(peer.requests) == 3, result
                assert peer.requests[1] == peer.requests[2]
                assert current["messages"][:len(saved["messages"])] == saved["messages"]
        finally:
            peer.release.set()
            peer.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--baseline", action="store_true")
    parser.add_argument("--child", nargs=2)
    args = parser.parse_args()
    if args.child:
        state, cfg = args.child
        with closing(Desktop(args.library, Path(state))) as desktop:
            desktop.run(cfg.encode(), b"Read the owned file.")
        return
    cases = (("missing",) if args.baseline else ("missing", "changed", "incompatible", "legacy", "intact",
                                               "intact-anthropic", "intact-gemini", "retry", "legacy-retry-route"))
    with tempfile.TemporaryDirectory(prefix="dunlin-native-resume-") as root:
        for mode in cases:
            folder = Path(root) / mode
            folder.mkdir()
            scenario(args.library, folder, mode, args.baseline)


if __name__ == "__main__":
    main()
