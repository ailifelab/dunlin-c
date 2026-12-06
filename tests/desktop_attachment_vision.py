"""Exercise a desktop attachment queue and a provider's real request codec."""
import base64
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import threading
import zlib

from protocol_e2e import TEXT as STREAM_TEXT, encoded, response_payload


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
protocol = sys.argv[2]
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_messages", [P, S], P),
    ("dc_workspace_request", [P, S], P),
    ("dc_run_message_with_secret", [P, S, S, S, P, S, S, C.POINTER(C.c_int)], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result


def read(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def png(rgb):
    def chunk(name, body):
        return (struct.pack(">I", len(body)) + name + body
                + struct.pack(">I", zlib.crc32(name + body)))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"\0" + rgb + b"\xff"))
            + chunk(b"IEND", b""))


def response(codec, index):
    reply = "ACK-{}".format(index)
    if codec == "responses":
        return dict(id="resp_" + str(index), status="completed", output=[
            dict(type="message", id="msg_" + str(index), role="assistant", status="completed",
                 content=[dict(type="output_text", text=reply, annotations=[])])])
    if codec == "anthropic":
        return dict(id="msg_" + str(index), type="message", role="assistant",
                    content=[dict(type="text", text=reply)], stop_reason="end_turn")
    if codec == "ollama":
        return dict(model="fixture", message=dict(role="assistant", content=reply),
                    done=True, done_reason="stop")
    if codec == "gemini":
        return dict(candidates=[dict(content=dict(role="model", parts=[dict(text=reply)]),
                                     finishReason="STOP")])
    return dict(choices=[dict(index=0, message=dict(role="assistant", content=reply), finish_reason="stop")])


requests = []


def stream_response(codec):
    if codec != "chat":
        return response_payload(codec, 2, True)
    chunks = [
        dict(index=0, delta=dict(content=text), finish_reason=None)
        for text in (STREAM_TEXT[:8], STREAM_TEXT[8:])
    ]
    chunks.append(dict(index=0, delta={}, finish_reason="stop"))
    return b"".join(b"data: " + encoded(dict(choices=[chunk])) + b"\n\n" for chunk in chunks) + b"data: [DONE]\n\n"


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        codec = "chat" if self.path.endswith("/chat/completions") else protocol
        requests.append((codec, payload))
        stream = payload.get("stream", False) or "alt=sse" in self.path
        if stream:
            body = stream_response(codec)
            media = "application/x-ndjson" if codec == "ollama" else "text/event-stream"
        else:
            body = json.dumps(response(codec, len(requests))).encode()
            media = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def data_url(value):
    prefix, bits = value.split(",", 1)
    assert prefix == "data:image/png;base64", prefix
    return base64.b64decode(bits, validate=True)


def projection(codec, body):
    images, text = [], []
    rows = body["input" if codec == "responses" else "contents" if codec == "gemini" else "messages"]
    for row in rows:
        if row.get("role") != "user":
            continue
        content = row["parts" if codec == "gemini" else "content"]
        if isinstance(content, str):
            text.append(content)
        else:
            for part in content:
                if part.get("type") == "input_image":
                    images.append(data_url(part["image_url"]))
                elif part.get("type") == "image_url":
                    images.append(data_url(part["image_url"]["url"]))
                elif part.get("type") == "image":
                    source = part["source"]
                    assert source["type"] == "base64" and source["media_type"] == "image/png", source
                    images.append(base64.b64decode(source["data"], validate=True))
                elif "inlineData" in part:
                    assert part["inlineData"]["mimeType"] == "image/png", part
                    images.append(base64.b64decode(part["inlineData"]["data"], validate=True))
                else:
                    text.append(part["text"])
        images.extend(base64.b64decode(part, validate=True) for part in row.get("images", []))
    return images, "\n".join(text)


with tempfile.TemporaryDirectory(prefix="dunlin-native-vision-") as temp, \
        http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    folder = Path(temp)
    data, work = folder / "private", folder / "project"
    data.mkdir(mode=0o700)
    work.mkdir()
    store = sdk.dc_open(os.fsencode(data))
    chat = b"chat"
    assert store and sdk.dc_add_chat(store, chat, b"Vision fixture", os.fsencode(work))

    def request(op, **arguments):
        arguments.setdefault("chat", chat.decode())
        return read(sdk.dc_workspace_request(store, json.dumps(dict(op=op, **arguments)).encode()))

    def ok(op, **arguments):
        result = request(op, **arguments)
        assert result["ok"], result
        return result.get("data")

    def run(model, prompt, **settings):
        config = ok("config.model", id=model, revision=revision)
        config.update(stream=False, desktop_tools="noTools")
        config.update(settings)
        committed = C.c_int()
        result = read(sdk.dc_run_message_with_secret(store, chat, json.dumps(config).encode(),
                                                    prompt.encode(), None, b"", None, C.byref(committed)))
        return result, committed.value

    def preview(target, policy="images"):
        return ok("chats.model.preview", target=target, revision=revision, imagePolicy=policy)

    def apply(plan):
        return request("chats.model.apply", target=plan["targetID"], revision=plan["configRevision"],
                       currentID=plan["currentID"], historyHash=plan["historyHash"], pendingID=plan["pendingID"],
                       currentImagePolicy=plan["currentImagePolicy"], imagePolicy=plan["imagePolicy"])

    def switch(plan):
        assert plan["canSwitch"], plan
        result = apply(plan)
        assert result["ok"], result

    def completed(model, prompt, **settings):
        result, committed = run(model, prompt, **settings)
        assert result["status"] == "completed" and committed, (protocol, result, committed)
        expected = STREAM_TEXT if settings.get("stream") else "ACK-{}".format(len(requests))
        assert result["text"] == expected, result

    try:
        endpoint = "http://127.0.0.1:{}/v1".format(server.server_port)
        models = [dict(id=name, name=name, endpoint=endpoint, model="fixture", protocolName=kind,
                       maxOutput=256, inputModalities=modalities, authentication="none")
                  for name, kind, modalities in [("vision", protocol, ["text", "image"]),
                                                ("plain", protocol, ["text"]),
                                                ("chat", "chat", ["text", "image"])]]
        revision = ok("config.save", revision=0, models=models, providers=[])["revision"]
        ok("chats.update", id="chat", field="model", value="vision")
        images = [png(b"\x12\x32\x52"), png(b"\x13\x33\x53")]
        names = ["first.png", "notes.txt", "second.png"]
        for name, payload, kind in zip(names, [images[0], b"owned-caption-marker", images[1]],
                                       ["png", "text", "png"]):
            path = folder / name
            path.write_bytes(payload)
            ok("attachments.queueFile", path=str(path), format=kind)
            path.unlink()
            if name == names[0]:
                stale = preview("chat")
        queue = ok("attachments.pendingList")
        incompatible = preview("plain")
        assert incompatible["pendingImageCount"] == 2 and not incompatible["canSwitch"], incompatible
        assert incompatible["reason"] == "model_switch_image_capability_unconfirmed", incompatible
        assert apply(stale)["error"] == "model_switch_history_changed"
        assert preview("chat")["pendingID"] == queue["revision"]
        settings = dict(desktop_attachment_queue=queue["revision"])
        rejected, committed = run("plain", "blocked", **settings)
        assert rejected["status"] == "failed" and not committed and not requests
        assert ok("attachments.pendingList") == queue, "image capability failure consumed the queue"
        completed("vision", "compare these captions", stream=True, **settings)
        assert ok("attachments.pendingList")["items"] == []
        observed, captions = projection(*requests[0])
        assert observed == images and "owned-caption-marker" in captions and "compare these captions" in captions

        canonical = read(sdk.dc_messages(store, chat))
        saved = [row["attachment"] for row in canonical if row.get("attachment")]
        assert [item["name"] for item in saved] == names, canonical
        assert "data:image" not in json.dumps(canonical) and "owned-caption-marker" not in json.dumps(canonical)
        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(data))
        assert store
        for entry, original in zip((saved[0], saved[2]), images):
            assert entry["sha256"] == hashlib.sha256(original).hexdigest()
            ok("attachments.read", sequence=entry["sequence"], canonicalHash=entry["canonicalHash"])
        completed("vision", "look again after restart")
        assert projection(*requests[-1])[0] == images

        switch(preview("chat"))
        completed("chat", "preserve my images through a protocol change")
        assert projection(*requests[-1])[0] == images and requests[-1][0] == "chat"
        blocked = preview("plain")
        assert not blocked["canSwitch"] and blocked["reason"] == "model_switch_image_capability_unconfirmed", blocked
        switch(preview("plain", "textOnly"))
        completed("plain", "text-only with references")
        assert projection(*requests[-1])[0] == []
        assert saved[0]["id"] in projection(*requests[-1])[1]
        assert read(sdk.dc_messages(store, chat))[:len(canonical)] == canonical

        chat = b"context"
        assert sdk.dc_add_chat(store, chat, b"Vision context fixture", os.fsencode(work))
        ok("chats.update", id="context", field="model", value="vision")
        context = dict(modelLimit=8192, deploymentLimit=0, selectedLimit=8192, outputLimit=4096,
                       requestedOutput=256, reserve=128, strategy="semantic", automatic=True,
                       threshold=.25, retainTurns=1, summaryOutput=256)

        def queue_image(name, payload):
            path = folder / name
            path.write_bytes(payload)
            ok("attachments.queueFile", path=str(path), format="png")
            path.unlink()
            return ok("attachments.pendingList")["revision"]

        first = len(requests)
        completed("vision", "first image before compaction", desktop_context=context,
                  desktop_attachment_queue=queue_image("old.png", images[0]))
        completed("vision", "old reference " * 180, desktop_context=context)
        completed("vision", "x" * 6600, desktop_context=context)
        summaries = [body for _, body in requests[first:] if "DUNLIN_CONTEXT_CHECKPOINT_V1" in json.dumps(body)]
        assert summaries, "semantic compaction was not exercised"
        assert all("data:image" not in json.dumps(body) and not projection(protocol, body)[0] for body in summaries)
        assert "Earlier conversation checkpoint" in json.dumps(requests[-1])

        context["omitHistoryImages"] = True
        completed("vision", "current image during omission", desktop_context=context,
                  desktop_attachment_queue=queue_image("current.png", images[1]))
        assert projection(*requests[-1])[0] == images[1:]
        assert "Earlier conversation checkpoint" in json.dumps(requests[-1])
        assert "_dunlin_queued_attachment_parent" not in json.dumps(requests[first:])
        context.update(modelLimit=65536, selectedLimit=65536, threshold=.95, omitHistoryImages=False)
        completed("vision", "restore historical pixels", desktop_context=context)
        assert projection(*requests[-1])[0] == images
    finally:
        if store:
            sdk.dc_close(store)
        server.shutdown()

print("PASS {} mixed queue, exact PNG bytes/order, restart, protocol switch, capability refusal, text-only downgrade and compaction".format(protocol))
