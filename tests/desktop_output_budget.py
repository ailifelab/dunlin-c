"""Output limits with no supported continuation retain the durable stopped outcome."""
import ctypes as C
import http.server
import json
import pathlib
import sys
import tempfile
import threading


library = C.CDLL(sys.argv[1])
protocol = sys.argv[2] if len(sys.argv) > 2 else "anthropic"
path, limit_field, limit_detail = {
    "anthropic": ("/v1/messages", "max_tokens", "Messages response was truncated"),
    "chat": ("/v1/chat/completions", "max_tokens", "model stopped at its token limit"),
    "responses": ("/v1/responses", "max_output_tokens", "Responses output token limit reached"),
}[protocol]
Pointer, String = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_open", [String], Pointer), ("dc_close", [Pointer], None),
    ("dc_free", [Pointer], None), ("dc_add_chat", [Pointer, String, String, String], C.c_int),
    ("dc_run_with_secret", [Pointer, String, String, String, Pointer, String], Pointer),
    ("dc_read_view", [String, String], Pointer),
]:
    function = getattr(library, name)
    function.argtypes, function.restype = args, result


def encode(value):
    return json.dumps(value).encode()


def decode(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        library.dc_free(pointer)


requests = []
fragment = "UNFINISHED-FIXTURE-" * 900
# Keep the original nonempty Chat input. A visible text prefix permits
# automatic continuation, while an empty capped answer cannot be appended.
visible_chat = protocol == "chat" and sys.platform == "darwin"


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.path == path
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(request)
        partial = len(requests) == 2
        answer = ("" if protocol == "chat" and not visible_chat and sys.platform == "darwin" else fragment) if partial else (
            "First complete response" if len(requests) == 1 else "Explicit follow-up complete")
        completion = 4096 if partial else 6
        if protocol == "anthropic":
            response = encode(dict(id="fixture-{}".format(len(requests)), type="message", role="assistant",
                                   model="fixture", content=[dict(type="text", text="" if partial else answer)],
                                   stop_reason="max_tokens" if partial else "end_turn",
                                   usage=dict(input_tokens=184, output_tokens=completion)))
        elif protocol == "chat":
            response = encode(dict(id="fixture-{}".format(len(requests)), object="chat.completion", model="fixture",
                                   choices=[dict(index=0, message=dict(role="assistant", content=answer),
                                                 finish_reason="length" if partial else "stop")],
                                   usage=dict(prompt_tokens=184, completion_tokens=completion, total_tokens=184+completion)))
        else:
            payload = dict(id=f"resp_{len(requests)}", object="response", model="fixture",
                           status="incomplete" if partial else "completed",
                           output=[dict(type="message", id=f"msg_{len(requests)}", role="assistant",
                                        status="incomplete" if partial else "completed",
                                        content=[dict(type="output_text", text=answer, annotations=[])])],
                           usage=dict(input_tokens=184, output_tokens=completion, total_tokens=184+completion))
            if partial:
                payload["incomplete_details"] = dict(reason="max_output_tokens")
            response = encode(payload)
        self.send_response(200)
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


server = http.server.HTTPServer(("127.0.0.1", 0), Peer)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory(prefix="dunlin-output-budget-") as temporary:
        root = pathlib.Path(temporary)
        workspace = root / "workspace"
        workspace.mkdir()
        directory = str(root).encode()
        store = library.dc_open(directory)
        assert store and library.dc_add_chat(store, b"owned", b"Budget fixture", str(workspace).encode())
        config = encode(dict(base_url="http://127.0.0.1:{}/v1".format(server.server_port),
                             model="fixture", protocol=protocol, max_tokens=4096,
                             stream=False, desktop_tools="noTools"))

        def turn(prompt):
            return decode(library.dc_run_with_secret(store, b"owned", config, prompt.encode(), None, b""))

        def view(operation):
            record = decode(library.dc_read_view(directory, encode(dict(op=operation, chat="owned"))))
            assert record["ok"], record
            return record["data"]

        if visible_chat:
            assert turn("Establish original history.")["status"] == "completed"
            prefix = view("chat.messages")
            result = turn("Request a long answer.")
            complete = fragment + "Explicit follow-up complete"
            assert result["status"] == "completed" and result["text"] == complete
            assert len(requests) == 3 and all(r[limit_field] == 4096 for r in requests)
            suffix = requests[-1]
            assert not suffix.get("tools") and not suffix.get("tool_choice")
            assert suffix["messages"][-2] == {"role": "assistant", "content": fragment}
            messages = view("chat.messages")
            assert messages[:-2] == prefix and messages[-2]["role"] == "user"
            assert messages[-1]["role"] == "assistant" and messages[-1]["content"] == complete
            assert view("chat.outcomes") == []
            library.dc_close(store)
            store = library.dc_open(directory)
            assert store and view("chat.messages") == messages and not view("chat.outcomes")
            library.dc_close(store)
            print("PASS bounded Chat text suffix, no tools, one persisted answer")
            visible_chat = False
            requests.clear()
            directory = str(root / "stopped").encode()
            (root / "stopped").mkdir(mode=0o700)
            store = library.dc_open(directory)
            assert store and library.dc_add_chat(store, b"owned", b"Budget fixture", str(workspace).encode())

        assert turn("Establish original history.")["status"] == "completed"
        prefix = view("chat.messages")
        result = turn("Request a long answer.")
        assert result["status"] == "budget" and result.get("budgetKind") == "model_output", result
        assert len(requests) == 2 and all(request[limit_field] == 4096 for request in requests)
        messages = view("chat.messages")
        assert messages[:len(prefix)] == prefix and len(messages) == len(prefix) + 1, messages
        assert messages[-1]["role"] == "user" and messages[-1]["content"] == "Request a long answer."
        outcomes = view("chat.outcomes")
        assert len(outcomes) == 1 and outcomes[0]["status"] == 4 and outcomes[0]["canContinue"], outcomes
        assert outcomes[0]["detail"] == limit_detail and outcomes[0]["budgetKind"] == "model_output", outcomes
        assert outcomes[0]["hasToolResults"] is False and "模型达到本次输出上限" in outcomes[0]["text"], outcomes
        library.dc_close(store)
        store = library.dc_open(directory)
        assert store and view("chat.outcomes") == outcomes and view("chat.messages") == messages
        assert turn("Continue with only a short answer.")["status"] == "completed"
        assert len(requests) == 3 and view("chat.messages")[:len(messages)] == messages
        assert "UNFINISHED-FIXTURE" not in json.dumps(requests[2])
        assert "First complete response" in json.dumps(requests[2])
        library.dc_close(store)
        print(f"PASS {protocol} {limit_field} at 4096 is a durable output-limit stop; explicit continuation retains history.")
finally:
    server.shutdown()
    server.server_close()
    thread.join(3)
