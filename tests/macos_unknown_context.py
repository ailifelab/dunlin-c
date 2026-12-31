"""在窗口未知时核对发出的请求、持久化原文及显式关闭行为。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_context_recent_turns import CHAT, Desktop, Peer, checkpoint, connect, encoded, messages


class ReadPeer(Peer):
    def do_POST(self):
        if not self.server.reading:
            return super().do_POST()
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append(raw)
        reads = [row for row in messages(raw) if row["role"] == "tool"]
        reply = dict(role="assistant", content="complete")
        if len(reads) < 6:
            index = str(len(reads))
            reply.update(content=None, tool_calls=[dict(id="read-" + index, type="function",
                function=dict(name="read_file", arguments=json.dumps(dict(path=index + ".txt"))))])
        reason = "tool_calls" if "tool_calls" in reply else "stop"
        body = encoded(dict(choices=[dict(message=reply, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def tool_chain(root, server):
    state = root / "chain"
    work = state / "work"
    state.mkdir(mode=0o700)
    work.mkdir()
    for index in range(6):
        (work / f"{index}.txt").write_text(str(index) * 13000)
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="readOnly", max_tokens=0,
                  desktop_context=dict(modelLimit=0, deploymentLimit=0, selectedLimit=0,
                    outputLimit=0, requestedOutput=0, reserve=512, strategy="semantic", automatic=True,
                    threshold=.25, retainTurns=2, summaryOutput=1024, localTriggerOnly=True))
    server.reading = True
    server.requests.clear()
    with Desktop(sys.argv[1], state) as desktop:
        assert desktop.lib.dc_add_chat(desktop.store, CHAT, CHAT, bytes(work))
        desktop.send("Read the six files", config)
        assert len(server.requests) == 7
        sent = [m for m in messages(server.requests[-1]) if m["role"] == "tool"]
        assert len(sent) == 6 and "pageTextCompacted" in sent[0]["content"]
        with connect(state / "conversations.sqlite") as db:
            saved = [m for m in checkpoint(db)["messages"] if m["role"] == "tool"]
            assert len(saved) == 6 and all(len(m["content"]) >= 13000 for m in saved)
            assert sent[-1]["content"] == saved[-1]["content"]
        print("PASS six reads, compacted early pages, exact newest receipt and six durable originals")


def exercise(root, server, strategy, automatic):
    state = root / (strategy + str(automatic))
    state.mkdir(mode=0o700)
    work = state / "work"
    work.mkdir()
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="noTools", max_tokens=0,
                  max_context_bytes=4194304, max_message_bytes=1048576)
    policy = dict(modelLimit=0, deploymentLimit=0, selectedLimit=0, outputLimit=0,
                  requestedOutput=0, reserve=512, strategy=strategy, automatic=True,
                  threshold=.8, retainTurns=2, summaryOutput=1024, localTriggerOnly=True)
    if automatic and "--legacy" not in sys.argv:
        config["desktop_context"] = policy
    elif not automatic:
        config["desktop_context_recovery"] = False
    old = ["early evidence " * 4200 + str(i) for i in range(3)]
    with Desktop(sys.argv[1], state) as desktop:
        assert desktop.lib.dc_add_chat(desktop.store, CHAT, CHAT, bytes(work))
        for prompt in old:
            desktop.send(prompt, config)
        assert old[0] in [m.get("content") for m in messages(server.requests[-1])]
        current = "Keep this turn" * 3000
        desktop.send(current, config)
        sent = [m.get("content") for m in messages(server.requests[-1])]
        assert (old[0] not in sent) == automatic
        assert old[-1] in sent and sent[-1] == current
        with connect(state / "conversations.sqlite") as db:
            assert [m["content"] for m in checkpoint(db)["messages"] if m["role"] == "user"] == old + [current]
            rows = db.execute("SELECT strategy,before_bytes,after_bytes FROM compaction_records WHERE status='committed'").fetchall()
            if automatic:
                assert rows and rows[-1][0] == strategy and rows[-1][1] > rows[-1][2], rows
            else:
                assert not rows
        print("PASS", strategy, automatic, "records", rows)


def retry_feedback(root):
    state = root / "retry"
    state.mkdir(mode=0o700)
    with Desktop(sys.argv[1], state) as desktop:
        lib = desktop.lib
        lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
        lib.dc_read_view.restype = C.c_void_p
        assert lib.dc_add_chat(desktop.store, CHAT, CHAT, bytes(root))
        detail = "model stopped at its token limit"
        messages = [dict(role="user", content="fixture")]
        for call in ("first", "next"):
            messages.extend([dict(role="assistant", content="", tool_calls=[
                dict(id=call, type="function", function=dict(name="run_code", arguments="{}"))]),
                dict(role="tool", tool_call_id=call, content="workflow_guest_assets_unavailable" if call=="first" else "ok")])
        saved = dict(messages=messages, active=False, status=4, detail=detail, _dunlin_run="next",
                     _dunlin_turn_outcomes=[dict(message=0, through=4, status=4, detail=detail, run="next")])
        with connect(state / "conversations.sqlite") as db:
            db.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(saved),))
            for index, call in enumerate(("first", "next")):
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES(?,'chat','fixture','{}','budget')", (call,))
                db.execute("""INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,result,
                    result_sequence,stage,outcome) VALUES('chat',?,?,?,'run_code','{}',?,?,'committed',?)""",
                    (call, 2*index+1, call, messages[2*index+2]["content"], 2*index+2, "failed" if not index else "completed"))
        query = b'{"op":"chat.outcomes","chat":"chat"}'
        outcome, = desktop.value(lib.dc_read_view(bytes(state), query))["data"]
        assert outcome["budgetKind"] == "model_output" and "已保存 2 次" in outcome["text"], outcome
        assert "workflow_guest_assets_unavailable" not in outcome["text"], outcome
        print("PASS retry counts both receipts without stale Guest failure")


with tempfile.TemporaryDirectory() as scratch, http.server.HTTPServer(("127.0.0.1", 0), ReadPeer) as peer:
    peer.requests = []
    peer.reading = False
    thread = threading.Thread(target=peer.serve_forever)
    thread.start()
    try:
        exercise(Path(scratch), peer, "semantic", True)
        exercise(Path(scratch), peer, "recent", True)
        exercise(Path(scratch), peer, "semantic", False)
        retry_feedback(Path(scratch))
        tool_chain(Path(scratch), peer)
    finally:
        peer.shutdown()
        thread.join()
