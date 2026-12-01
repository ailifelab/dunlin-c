#!/usr/bin/env python3
"""Local hard limit after one oversized settled batch, with real read receipts."""
import ctypes
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys
from threading import Thread
from tempfile import TemporaryDirectory

from desktop_fixture_sqlite import isolated_sqlite

lib = ctypes.CDLL(sys.argv[1])
mode = sys.argv[2]
pointer, string = ctypes.c_void_p, ctypes.c_char_p
for name, args, result in (
    ("dc_open", [string], pointer),
    ("dc_close", [pointer], None),
    ("dc_add_chat", [pointer, string, string, string], ctypes.c_int),
    ("dc_run", [pointer, string, string, string, pointer], pointer),
    ("dc_free", [pointer], None),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result

prompt = "Read the project files and report their exact labels."
names = ["state-a.txt"] if mode == "single" else ["state-a.txt", "state-b.txt"]
receipts = {name: f"{name}: OWNED-{i}\n" + "0123456789" * 2800 + "\n" for i, name in enumerate(names)}
calls = [
    {"id": f"read-{i}", "type": "function", "function": {
        "name": "read_file", "arguments": json.dumps({"path": name})}}
    for i, name in enumerate(names)
]
requests, summaries, historical = [], [], []


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        rows = request["messages"]
        message, finish = {"content": "Earlier turn complete."}, "stop"
        last = rows[-1].get("content") or ""
        if last.startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
            assert not request.get("tools")
            if "supplied tool receipts" in last:
                summaries.append(rows)
                results = [row for row in rows if row["role"] == "tool"]
                assert len(results) == 1
                result = results[0]
                index = int(result["tool_call_id"].split("-")[-1])
                assistant = next(row for row in rows if row.get("tool_calls"))
                assert assistant["tool_calls"] == [calls[index]]
                label = f"OWNED-{index}"
                message = {"content": f"Verified {label} from {names[index]}."
                           if label in result["content"] else "No labels in this fragment."}
            else:
                historical.append(rows)
                message = {"content": "Earlier conversation facts retained."}
        elif any(row["role"] == "user" and row["content"] == prompt for row in rows):
            requests.append(rows)
            if len(requests) == 1:
                message, finish = {"content": None, "tool_calls": calls}, "tool_calls"
            else:
                assert len(requests) == 2
                assert rows[-len(calls)-1]["tool_calls"] == calls
                for i, row in enumerate(rows[-len(calls):]):
                    assert row["role"] == "tool" and row["tool_call_id"] == calls[i]["id"]
                    assert f"Verified OWNED-{i}" in row["content"]
                    assert len(row["content"]) < len(receipts[names[i]])
                message = {"content": "All labels verified."}
        body = json.dumps({"choices": [{"index": 0, "message": dict(message, role="assistant"),
                                        "finish_reason": finish}]}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run(store, config, text):
    result = lib.dc_run(store, b"batch", json.dumps(config).encode(), text.encode(), None)
    assert result
    try:
        return json.loads(ctypes.string_at(result))
    finally:
        lib.dc_free(result)


with TemporaryDirectory(prefix="dunlin-large-batch-") as scratch, \
        ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
    thread = Thread(target=server.serve_forever)
    thread.start()
    try:
        root = Path(scratch)
        state, work = root / "state", root / "work"
        state.mkdir(mode=0o700)
        work.mkdir()
        for name, content in receipts.items():
            (work / name).write_text(content)
        store = lib.dc_open(str(state).encode())
        assert store and lib.dc_add_chat(store, b"batch", b"Local budget", str(work).encode())
        seed = {"base_url": f"http://127.0.0.1:{server.server_port}/v1", "model": "fixture",
                "protocol": "chat", "stream": False, "max_tokens": 256,
                "max_output_bytes": 65536, "desktop_tools": "readOnly"}
        try:
            if mode in ("history", "history-small"):
                for i in range(2):
                    padding = "Earlier details. " * 75 if mode == "history" else ""
                    assert run(store, seed, f"Earlier question {i}. {padding}")["status"] == "completed"
            config = dict(seed, desktop_context={
                "modelLimit": 32768, "deploymentLimit": 0, "selectedLimit": 5200,
                "outputLimit": 4096, "requestedOutput": 256, "reserve": 128,
                "strategy": "semantic", "automatic": mode != "disabled",
                "threshold": .8, "retainTurns": 2, "summaryOutput": 256})
            outcome = run(store, config, prompt)
        finally:
            lib.dc_close(store)
        with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
            tools = sql.execute("SELECT stage,outcome,result FROM tool_records ORDER BY id").fetchall()
        print(json.dumps({"mode": mode, "status": outcome["status"], "text": outcome["text"],
                          "requests": len(requests), "summaries": len(summaries),
                          "history_summaries": len(historical), "receipts": len(tools)},
                         ensure_ascii=False), flush=True)
        assert len(tools) == len(names)
        for (stage, status, result), name in zip(tools, names):
            saved = json.loads(result)
            assert (stage, status, saved["path"], saved["text"], saved["sha256"]) == (
                "committed", "completed", name, receipts[name], sha256(receipts[name].encode()).hexdigest()
            )
        if mode == "disabled":
            assert outcome["status"] == "budget" and len(requests) == 1 and not summaries
        else:
            assert outcome["status"] == "completed" and outcome["text"] == "All labels verified."
            assert len(requests) == 2 and summaries
            assert bool(historical) == (mode in ("history", "history-small"))
            assert any("Earlier conversation facts retained." in (row["content"] or "")
                       for row in requests[-1]) == (mode == "history")
    finally:
        server.shutdown()
        thread.join()
