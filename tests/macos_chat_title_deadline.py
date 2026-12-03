"""Check that optional chat naming respects a settled macOS Desktop turn."""
import argparse
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import tempfile
import threading
import time

from desktop_context_summary_timeout import completion_stream
from desktop_skill_draft_management import SDK, wire


PROMPTS = ("Summarize the invoice totals", "Break down taxes by quarter",
           "List unmatched purchase orders")
ANSWER = "The report is ready."
TITLE = "采购订单核对"
DEADLINE_MS = 1200

Event = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)
Cancelled = C.CFUNCTYPE(C.c_int, C.c_void_p)


class Hooks(C.Structure):
    _fields_ = [("user", C.c_void_p), ("event", Event), ("approve", C.c_void_p),
                ("cancelled", Cancelled)]


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = payload["messages"]
        is_title = messages[0]["content"].startswith("DUNLIN_CHAT_TOPIC_V1:")
        if is_title:
            peer.title_inputs.append(json.loads(messages[-1]["content"]))
            peer.title_received.set()
            if peer.case in ("deadline", "cancel"):
                peer.release.wait(12)
                return
            response = "# Invalid title" if peer.case == "invalid" else "  " + TITLE + "\n"
        else:
            peer.prompts.append(messages[-1]["content"])
            if peer.case == "deadline" and len(peer.prompts) == len(PROMPTS):
                time.sleep(.5)
            response = ANSWER
        body = completion_stream(dict(choices=[dict(message=dict(role="assistant", content=response),
                                                   finish_reason="stop")],
                                      usage=dict(prompt_tokens=10, completion_tokens=4, total_tokens=14)))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check(sdk, root, case, expect_baseline):
    data = root / case
    data.mkdir(mode=0o700)
    chat = b"owned-topic"
    committed, stopped = [], threading.Event()
    spend_remaining_budget = False

    @Event
    def observe(_, name, value):
        if name == b"chat.commit" and json.loads(value).get("settlesModel"):
            committed.append(time.monotonic())
            if spend_remaining_budget:
                time.sleep(DEADLINE_MS / 1000)

    @Cancelled
    def cancelled(_):
        return stopped.is_set()

    hooks = Hooks(None, observe, None, cancelled)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.case, peer.prompts, peer.title_inputs = case, [], []
        peer.title_received, peer.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        config = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="owned-title",
                      protocol="chat", stream=True, desktop_auth="none", desktop_tools="noTools",
                      timeout_ms=3000, desktop_topic_title=True)
        if case != "unlimited":
            config["task_timeout_ms"] = DEADLINE_MS
        settings = wire(config)
        skipped = case == "spent" and not expect_baseline
        titled = case in ("fast", "unlimited") or (case == "spent" and expect_baseline)
        expected_title = TITLE if titled else "Manual title" if case == "renamed" else PROMPTS[0]
        owner = sdk.lib.dc_open(os.fsencode(data))
        assert owner

        def run(prompt):
            result = sdk.take(sdk.lib.dc_run_with_secret(owner, chat, settings, prompt.encode(), C.byref(hooks), b""))
            assert (result["status"], result["text"]) == ("completed", ANSWER), (case, result)

        def assert_persisted(messages):
            rows = sdk.take(sdk.lib.dc_chats(owner))
            assert len(rows) == 1 and rows[0]["title"] == expected_title, (case, rows)
            actual = [(row["role"], row["content"]) for row in sdk.take(sdk.lib.dc_messages(owner, chat))]
            assert actual == [entry for prompt in messages for entry in (("user", prompt), ("assistant", ANSWER))], actual

        def cancel_title():
            if peer.title_received.wait(5):
                time.sleep(.2)
                stopped.set()

        cancel_thread = None
        try:
            assert sdk.lib.dc_add_chat(owner, chat, "新聊天".encode(), b"")
            for prompt in PROMPTS[:-1]:
                run(prompt)
            assert peer.title_inputs == [], peer.title_inputs
            if case == "renamed":
                assert sdk.lib.dc_rename_chat(owner, chat, expected_title.encode())
            if case == "cancel":
                cancel_thread = threading.Thread(target=cancel_title, daemon=True)
                cancel_thread.start()
            committed.clear()
            start = time.monotonic()
            spend_remaining_budget = case == "spent"
            run(PROMPTS[-1])
            spend_remaining_budget = False
            elapsed = round((time.monotonic() - start) * 1000)
            assert len(committed) == 1, (case, committed)
            commit_ms = round((committed[0] - start) * 1000)
            assert peer.prompts == list(PROMPTS), peer.prompts
            assert peer.title_inputs == ([] if skipped or case == "renamed" else [list(PROMPTS)]), peer.title_inputs
            assert_persisted(PROMPTS)
            print(f"{case}: completed in {elapsed} ms, answer committed at {commit_ms} ms, "
                  f"title requests={len(peer.title_inputs)}, title={expected_title!r}", flush=True)
            if case == "deadline":
                if expect_baseline:
                    assert elapsed >= 7500, elapsed
                else:
                    assert 450 <= commit_ms < DEADLINE_MS and 950 <= elapsed <= DEADLINE_MS + 250, (commit_ms, elapsed)
            if case == "cancel":
                assert stopped.is_set() and elapsed < DEADLINE_MS, elapsed
                stopped.clear()
            sdk.lib.dc_close(owner)
            owner = None
            owner = sdk.lib.dc_open(os.fsencode(data))
            assert owner
            assert_persisted(PROMPTS)
            followup = "Identify the missing receipts"
            run(followup)
            if skipped:
                expected_title = TITLE
                assert peer.title_inputs == [list(PROMPTS)], peer.title_inputs
            assert_persisted((*PROMPTS, followup))
            assert len(peer.title_inputs) == (0 if case == "renamed" else 1), peer.title_inputs
        finally:
            peer.release.set()
            if cancel_thread:
                cancel_thread.join()
            if owner:
                sdk.lib.dc_close(owner)
            peer.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--expect-baseline", action="store_true")
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    p, s = C.c_void_p, C.c_char_p
    for name, parameters, result in (
        ("dc_run_with_secret", [p, s, s, s, C.POINTER(Hooks), s], p),
        ("dc_chats", [p], p),
        ("dc_rename_chat", [p, s, s], C.c_int),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = parameters, result
    with tempfile.TemporaryDirectory(prefix="chat-title-", dir=args.scratch) as folder:
        for case in ("deadline", "spent", "fast", "unlimited", "cancel", "invalid", "renamed"):
            check(sdk, Path(folder), case, args.expect_baseline)


if __name__ == "__main__":
    main()
