#!/usr/bin/env python3
"""Scripted native-protocol read guidance regression, separate from live acceptance."""
import argparse
import ctypes as C
import hashlib
import json
from pathlib import Path
import sqlite3
import tempfile
import subprocess
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread, Event as Signal

from macos_desktop_auto_continue import load_sdk, Hooks, Event, Approve, Cancel, encode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--media", action="store_true")
    parser.add_argument("--protocol", choices=("anthropic", "chat"), default="anthropic")
    parser.add_argument("--cold", action="store_true")
    parser.add_argument("--tamper-limit", action="store_true")
    parser.add_argument("--explicit-limit", action="store_true")
    args = parser.parse_args()
    args.scratch = args.scratch.resolve(strict=True)
    if args.tamper_limit and (not args.cold or args.explicit_limit):
        parser.error("--tamper-limit requires --cold and an implicit limit")
    sdk = load_sdk(args.library.resolve(strict=True))
    requests, events, approvals = [], [], []
    calls = [("missing", "missing/manifest.txt"), ("manifest", "manifest.txt")]
    calls += [("read-" + str(i), "source-" + str(i) + ".h") for i in range(10)]
    thought = dict(type="thinking", thinking="Owned native continuation.", signature="owned-read-note-signature")
    at_receipt, release = Signal(), Signal()

    class Peer(BaseHTTPRequestHandler):
        def log_message(self, *_): pass
        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(request)
            if args.protocol == "anthropic":
                index = sum(b["type"] == "tool_result" for m in request["messages"] for b in m["content"])
            else:
                index = sum(m["role"] == "tool" for m in request["messages"])
            if args.cold and len(requests) == 4:
                at_receipt.set()
                release.wait(20)
            if index < len(calls):
                call, path = calls[index]
                blocks = [thought, dict(type="tool_use", id=call, name="read_file",
                    input=dict(path=path, offset=0, max_bytes=4096))]
            else:
                blocks = [dict(type="text", text="Completed ten owned sources after correcting the missing parent.")]
            body = encode(dict(id="owned-" + str(index), type="message", role="assistant",
                model="fixture", content=blocks, stop_reason="tool_use" if index < len(calls) else "end_turn",
                usage=dict(input_tokens=20, output_tokens=20)))
            if args.protocol == "chat":
                message = dict(role="assistant", content=None, tool_calls=[dict(id=calls[index][0],
                    type="function", function=dict(name="read_file", arguments=json.dumps(blocks[-1]["input"])))]) if index < len(calls) else dict(role="assistant", content=blocks[0]["text"])
                body = encode(dict(choices=[dict(message=message, finish_reason="tool_calls" if index < len(calls) else "stop")]))
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try: self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError): pass

    @Event
    def event(_, name, detail):
        if name == b"turn.auto_continue": events.append(json.loads(detail))
    @Approve
    def approve(_, name, arguments):
        approvals.append((name.decode(), arguments.decode()))
        return 0
    @Cancel
    def cancel(_): return 0

    def take(pointer):
        assert pointer
        try: return json.loads(C.string_at(pointer))
        finally: sdk.dc_free(pointer)

    with tempfile.TemporaryDirectory(prefix="native-read-note-", dir=args.scratch) as folder:
        root = Path(folder)
        state, project = root / "state", root / "project"
        state.mkdir(mode=0o700)
        project.mkdir(mode=0o700)
        texts = {}
        for i in range(10):
            name = "source-" + str(i) + ".h"
            texts[name] = "/* 中文 owned source " + str(i) + " */\n"
            (project / name).write_text(texts[name])
        (project / "manifest.txt").write_text("\n".join(texts) + "\n")
        owner = worker = None
        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
            thread = Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                owner = sdk.dc_open(bytes(state)); assert owner
                assert take(sdk.dc_workspace_request(owner, encode(dict(op="projects.create", id="owned",
                    name="Owned", path=str(project), instructions="", model="", policy="ask", context=[]))))["ok"]
                assert sdk.dc_add_chat(owner, b"owned", b"Owned native read projection", bytes(project))
                worker = sdk.dc_open_chat_worker(owner, b"owned"); assert worker
                cfg = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                    protocol=args.protocol, stream=False, max_tokens=512, desktop_tools="readOnly")
                if args.media: cfg["desktop_input_modalities"] = ["text", "image"]
                if args.explicit_limit: cfg["max_messages"] = 4096
                committed = C.c_int()
                prompt = "Use read_file to read manifest.txt 清单 and 全部完整 source files. Correct the missing parent and finish."
                if args.cold:
                    sdk.dc_close(worker); worker = None
                    sdk.dc_close(owner); owner = None
                    child = subprocess.Popen([sys.executable, __file__, "--child", str(args.library.resolve()),
                        str(state), json.dumps(cfg), prompt], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    try:
                        reached = at_receipt.wait(10)
                    finally:
                        if child.poll() is None: child.kill()
                        stdout, stderr = child.communicate(timeout=5)
                        release.set()
                    assert reached, ("child did not reach changing hint", len(requests), child.returncode,
                        stdout.decode(errors="replace"), stderr.decode(errors="replace"))
                    assert child.returncode < 0 and not stdout and not stderr, (child.returncode, stdout, stderr)
                    with sqlite3.connect(state / "conversations.sqlite") as db:
                        before_messages = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()[0]
                        before_records = db.execute("SELECT call_id,stage,outcome,result FROM tool_records WHERE chat='owned' ORDER BY id").fetchall()
                        if args.tamper_limit:
                            run_id, raw = db.execute("SELECT id,snapshot FROM run_records WHERE chat='owned' ORDER BY started DESC LIMIT 1").fetchone()
                            frozen = json.loads(raw)
                            if args.media:
                                assert frozen["max_messages"] == 4096
                            else:
                                assert "max_messages" not in frozen
                            frozen["max_messages"] = 2048
                            db.execute("UPDATE run_records SET snapshot=? WHERE id=?", (json.dumps(frozen), run_id))
                    owner = sdk.dc_open(bytes(state)); assert owner
                    worker = sdk.dc_open_chat_worker(owner, b"owned"); assert worker
                    result = take(sdk.dc_run_message_with_live_permissions(worker, b"owned", encode(cfg), None,
                        C.byref(Hooks(None, event, approve, cancel)), b"owned-loopback-token", None,
                        C.byref(committed), None, None, None, None))
                else:
                    result = take(sdk.dc_run_message_with_live_permissions(worker, b"owned", encode(cfg), prompt.encode(),
                        C.byref(Hooks(None, event, approve, cancel)), b"owned-loopback-token", None,
                        C.byref(committed), None, None, None, None))
                with sqlite3.connect(state / "conversations.sqlite") as db:
                    records = db.execute("SELECT call_id,stage,outcome,result FROM tool_records WHERE chat='owned' ORDER BY id").fetchall()
                    saved = json.loads(db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()[0])
                    snapshots = [json.loads(row[0]) for row in db.execute("SELECT snapshot FROM run_records WHERE chat='owned' ORDER BY started")]
            finally:
                if worker: sdk.dc_close(worker)
                if owner: sdk.dc_close(owner)
                peer.shutdown(); thread.join()
        outcome = dict(result=result, requests=requests, events=events, approvals=approvals,
            records=records, checkpoint=saved,
            snapshots=snapshots,
            case=dict(protocol=args.protocol, media=args.media, cold=args.cold,
                tamper_limit=args.tamper_limit, explicit_limit=args.explicit_limit),
            scope="Loopback scripted Anthropic, real C runtime/files, changing request-only guidance across native continuation and round slice; not a real model or native UI.")
        args.report.write_text(json.dumps(outcome, ensure_ascii=False, indent=2) + "\n")
        if args.tamper_limit:
            assert result["status"] == "busy", result
            assert len(requests) == 4 and not events and not approvals
            assert records == before_records and len(records) == 3
            assert saved == json.loads(before_messages)
            print("PASS unexpected implicit frozen message limit refused before transport; settled observations unchanged")
            return
        assert result["status"] == "completed", (result, len(requests))
        assert len(requests) == len(calls) + 1 + args.cold
        # 冷启后仍有九次工具调用，超过桌面每段八轮的上限。
        assert events == [{"segment": 2, "reason": "round_slice"}], events
        if args.cold: assert requests[3] == requests[4]
        assert not approvals
        assert [r[0] for r in records] == [c[0] for c in calls]
        assert all(r[1] == "committed" for r in records)
        assert records[0][2] == "failed" and all(r[2] == "completed" for r in records[1:])
        notes = []
        for index, request in enumerate(requests):
            assert "_dunlin_transient_input" not in json.dumps(request)
            if args.protocol == "anthropic":
                blocks = [b for m in request["messages"] for b in m["content"]]
                assert all(b == thought for b in blocks if b["type"] == "thinking")
                assert sum(b["type"] == "thinking" for b in blocks) == sum(b["type"] == "tool_result" for b in blocks)
            else:
                blocks = [dict(type="text", text=m.get("content", "") or "") for m in request["messages"]]
            current = [b["text"] for b in blocks if b["type"] == "text" and "Pending batch:" in b["text"]]
            assert len(current) <= 1
            notes += current
        assert len(set(notes)) > 2
        assert not any("Pending batch:" in str(m.get("content", "")) for m in saved["messages"])
        assert "_dunlin_transient_input" not in json.dumps(saved)
        for name, text in texts.items():
            pages = [json.loads(r[3]) for r in records]
            pages = [page for page in pages if page.get("path") == name]
            assert len(pages) == 1 and pages[0]["sha256"] == hashlib.sha256(text.encode()).hexdigest()
    print(f"PASS read guidance retains canonical prefix: protocol={args.protocol}, media={args.media}, cold={args.cold}, automatic_slices={len(events)}; paired failure, ten files, no approvals/replay")


def child_run(library, state, cfg, prompt):
    sdk = load_sdk(Path(library))
    owner = sdk.dc_open(state.encode()); assert owner
    worker = sdk.dc_open_chat_worker(owner, b"owned"); assert worker
    event, approve, cancel = Event(lambda *_: None), Approve(lambda *_: 0), Cancel(lambda *_: 0)
    committed = C.c_int()
    try:
        pointer = sdk.dc_run_message_with_live_permissions(worker, b"owned", cfg.encode(), prompt.encode(),
            C.byref(Hooks(None, event, approve, cancel)), b"owned-loopback-token", None,
            C.byref(committed), None, None, None, None)
        if pointer: sdk.dc_free(pointer)
    finally:
        sdk.dc_close(worker); sdk.dc_close(owner)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--child": child_run(*sys.argv[2:])
    else: main()
