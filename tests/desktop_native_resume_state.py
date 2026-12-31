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
VIEW = "_dunlin_native_projection"
VIEW_DIGEST = "_dunlin_native_projection_digest"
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
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        request = json.loads(raw)
        peer = self.server
        auxiliary = "DUNLIN_CONTEXT_CHECKPOINT_V1:" in json.dumps(request)
        if auxiliary:
            peer.auxiliary.append(request)
        else:
            peer.requests.append(request)
            peer.primary_wire.append(raw)
        step = len(peer.requests)
        proposal_step = 2 if peer.overflow else 1
        if step == proposal_step + 1 and not (peer.retry or peer.seeding or auxiliary):
            peer.at_receipt.set()
            peer.release.wait(20)
        if peer.overflow and step == 1 and not (peer.seeding or auxiliary):
            status, body = 400, b'{"error":{"code":"context_length_exceeded"}}'
        elif step == 2 and peer.retry:
            status, body = 503, b'{"error":{"message":"Owned fixture interruption"}}'
        else:
            status = 200
            body = response_payload(peer.protocol, 1 if step == proposal_step and not (peer.seeding or auxiliary)
                                    else 2, False)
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
    projected = mode.startswith("projection-")
    file_text = 'Owned receipt start. ' + 'Complete synthetic observation. ' * 340 + ' Owned receipt end.' if projected else TEXT
    (work / "observed.txt").write_text(file_text)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer:
        peer.requests, peer.retry = [], mode in ("retry", "legacy-retry-route")
        peer.primary_wire = []
        peer.auxiliary, peer.seeding = [], projected
        peer.overflow = mode == "projection-overflow"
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
                if projected:
                    repeat = 55 if mode == "projection-crossing" else 530
                    for i in range(3):
                        question = (f"Prior owned input {i}. " + "Earlier sample words. " * repeat).encode()
                        assert desktop.run(cfg, question)["status"] == "completed"
                    peer.requests.clear()
                    peer.primary_wire.clear()
                    peer.seeding = False
                    crossing_limit = 16000 if sys.platform == "darwin" else 14000
                    limit = crossing_limit if mode == "projection-crossing" else 16384
                    policy = dict(modelLimit=limit, deploymentLimit=0, selectedLimit=limit, outputLimit=512,
                                  requestedOutput=256, reserve=128, strategy="semantic", automatic=True,
                                  threshold=.42 if mode == "projection-crossing" else .25,
                                  retainTurns=1, summaryOutput=128)
                    if not peer.overflow:
                        cfg = json.dumps(dict(json.loads(cfg), desktop_context=policy)).encode()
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
            initial_requests = 3 if peer.overflow else 2
            assert len(peer.requests) == initial_requests and OPAQUE in json.dumps(peer.requests[-1])
            [(call, stage, raw)] = receipts
            assert call and stage == "committed" and json.loads(raw)["text"] == file_text
            [proposal] = [row for row in saved["messages"] if row.get("tool_calls")]
            assert OPAQUE in json.dumps(proposal)
            if not baseline:
                assert len(proposal[PROOF]) == 64, proposal.keys()
            initial_auxiliary = len(peer.auxiliary)
            if projected:
                if peer.overflow:
                    assert initial_auxiliary >= 1
                else:
                    assert initial_auxiliary == (0 if mode == "projection-crossing" else 1), (mode, initial_auxiliary)
                if not baseline:
                    proof = saved[VIEW]
                    assert len(proposal[VIEW_DIGEST]) == 64 and OPAQUE not in json.dumps(proof)
                    assert file_text not in json.dumps(proof)
                    assert ("recipe" in proof) == (mode != "projection-crossing")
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
            elif mode == "transient-stored":
                next(row for row in saved["messages"] if row.get("role") == "tool")["_dunlin_transient_input"] = True
            elif mode == "incompatible":
                proposal["_dunlin_provider"]["protocol"] = "anthropic"
            elif mode == "legacy":
                proposal.pop(PROOF)
            elif mode == "projection-missing":
                saved.pop(VIEW)
            elif mode == "projection-corrupt":
                saved[VIEW]["recipe"].reverse()
            elif mode == "projection-source":
                saved["messages"][0]["content"] = "Owned revised earlier input."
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
            assert all(text not in json.dumps(shown) for text in (OPAQUE, PROOF, VIEW_DIGEST))
            print(f"{mode}: status={result['status']}, total_requests={len(peer.requests)}, "
                  f"same_checkpoint={current == saved}, exact_receipts=True, "
                  f"auxiliary={initial_auxiliary}->{len(peer.auxiliary)}", flush=True)
            if baseline and projected:
                assert result["status"] == "completed" and len(peer.requests) == 3
                assert peer.requests[1] != peer.requests[2] and len(peer.auxiliary) > initial_auxiliary
            elif baseline:
                assert result["status"] == "completed" and len(peer.requests) == 3
                assert OPAQUE not in json.dumps(peer.requests[-1])
            elif mode in ("missing", "changed", "transient-stored", "incompatible", "retry", "legacy-retry-route",
                          "projection-missing", "projection-corrupt"):
                expected_reason = {
                    "missing": "第 1 个工具提案（消息 2，工具：read_file）缺少模型原生续接块",
                    "changed": "已保存的续接内容与其摘要不一致",
                    "transient-stored": "临时输入",
                    "incompatible": "原生续接块协议与当前协议 responses 不一致",
                    "retry": "缺少模型原生续接块",
                    "legacy-retry-route": "当前请求协议为 chat",
                    "projection-missing": "上下文投影快照缺失",
                    "projection-corrupt": "上下文投影快照与保存的校验摘要不一致",
                }[mode]
                assert result["status"] == "failed" and DETAIL in result["text"], result
                assert expected_reason in result["text"], (mode, expected_reason, result["text"])
                assert len(peer.requests) == 2 and current == saved and len(peer.auxiliary) == initial_auxiliary
            elif mode == "projection-source":
                assert result["status"] == "budget" and "视图与当前续接历史不匹配" in result["text"], result
                assert len(peer.requests) == 2 and current["messages"] == saved["messages"]
                assert len(peer.auxiliary) == initial_auxiliary
            else:
                assert result["status"] == "completed" and len(peer.requests) == initial_requests + 1, result
                assert peer.requests[-2] == peer.requests[-1]
                assert peer.primary_wire[-2] == peer.primary_wire[-1]
                assert current["messages"][:len(saved["messages"])] == saved["messages"]
                assert len(peer.auxiliary) == initial_auxiliary and VIEW not in current
        finally:
            peer.release.set()
            peer.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--baseline", action="store_true")
    parser.add_argument("--projection-only", action="store_true")
    parser.add_argument("--child", nargs=2)
    args = parser.parse_args()
    if args.child:
        state, cfg = args.child
        with closing(Desktop(args.library, Path(state))) as desktop:
            desktop.run(cfg.encode(), b"Read the owned file.")
        return
    projection_cases = ("projection-crossing", "projection-compact", "projection-missing", "projection-corrupt",
                        "projection-source", "projection-overflow")
    if args.baseline:
        cases = ("projection-crossing",) if args.projection_only else ("missing",)
    elif args.projection_only:
        cases = projection_cases
    else:
        cases = ("missing", "changed", "transient-stored", "incompatible", "legacy", "intact", "intact-anthropic", "intact-gemini",
                 "retry", "legacy-retry-route", *projection_cases)
    with tempfile.TemporaryDirectory(prefix="dunlin-native-resume-") as root:
        for mode in cases:
            folder = Path(root) / mode
            folder.mkdir()
            scenario(args.library, folder, mode, args.baseline)


if __name__ == "__main__":
    main()
