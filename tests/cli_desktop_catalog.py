"""用真实的桌面命令宿主验证大目录、跨页读取和最后一个模型的实际派发。"""
from contextlib import closing, contextmanager
import http.server
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time

from cli_desktop_controls import cli, encode, invoke, prepare, running_owner, sdk


class Generation(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append((self.path, payload["model"], payload["messages"][-1]["content"],
                                  bool(self.headers.get("Authorization")), bool(payload.get("tools"))))
        message = dict(role="assistant", content="last-model-reply")
        if payload.get("stream"):
            chunks = [dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
                      dict(choices=[dict(index=0, delta={}, finish_reason="stop")])]
            body = ("".join("data: " + json.dumps(chunk) + "\n\n" for chunk in chunks) + "data: [DONE]\n\n").encode()
            media = "text/event-stream"
        else:
            body = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason="stop")])).encode()
            media = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


@contextmanager
def owned_model():
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Generation) as server:
        server.calls = []
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def read_page(root, section, start, count, snapshot=None):
    token = [snapshot] if snapshot else []
    reply = invoke(root, "catalog", section, str(start), str(count), *token)
    page = reply["data"]
    assert reply["ok"] and set(page) == {section, "snapshot", "next_offset", "has_more"}
    assert isinstance(page["snapshot"], str) and page["snapshot"]
    assert not snapshot or snapshot == page["snapshot"]
    assert isinstance(page["has_more"], bool) and type(page["next_offset"]) is int
    assert start + len(page[section]) == page["next_offset"]
    assert len(page[section]) <= count and (not page["has_more"] or page["next_offset"] > start)
    return page


def verify(base, count, server):
    root, catalog, store, request, saved = prepare(base, count=count)
    try:
        route = dict(endpoint=f"http://127.0.0.1:{server.server_port}/v1", authentication="none",
                     protocolName="chat")
        provider = dict(route, id="p", name="供应商", routeID="route")
        names = ["分组 " + "模型" * 12 + str(i) for i in range(count)]
        models = [dict(route, id="m" + str(i), providerID="p", name=names[i], model="wire-" + str(i),
                       maxOutput=256, contextLimit=32768, systemPrompt="PRIVATE_PROMPT") for i in range(count)]
        request("config.save", revision=saved["revision"], providers=[provider], models=models)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    last = count - 1
    assert invoke(root, "models", str(last), "1")["models"][0]["id"] == "m" + str(last)
    print("PASS offline", count, flush=True)
    with running_owner(base, root):
        legacy = invoke(root, "catalog")["data"]
        assert set(legacy) == {"models", "providers", "projects"}
        assert len(legacy["models"]) == count
        if count == 1000:
            assert len(json.dumps(legacy, ensure_ascii=False, separators=(",", ":")).encode()) > 128 * 1024
        print("PASS online", count, flush=True)
        merged = []
        snapshot = None
        while True:
            page = read_page(root, "models", len(merged), 97, snapshot)
            snapshot = page["snapshot"]
            merged.extend(page["models"])
            if not page["has_more"]:
                break
        assert merged == legacy["models"]
        assert [item["name"] for item in merged] == names
        assert all(set(item) == {"id", "name", "providerID", "model"} for item in merged)
        assert not read_page(root, "models", count, 1, snapshot)["models"]
        for key in ("providers", "projects"):
            assert read_page(root, key, 0, 25, snapshot)[key] == legacy[key]
        for invalid in [("models",), ("secret", "0", "1"), ("models", "-1", "3"),
                        ("providers", "0", "0"), ("projects", "1", "101"), ("models", "0", "1", "")]:
            invoke(root, "catalog", *invalid, code=64)
        failed = invoke(root, "catalog", "models", str(count + 1), "1", snapshot, code=1)
        assert not failed["ok"] and failed["data"]["error"] == "catalog_offset_out_of_range"
        selection = "wire-" + str(last)
        action = ("start", "route", selection, "last-call", "Choose last")
        task = invoke(root, *action)["data"]["id"]
        until = time.monotonic() + 30
        while True:
            state = invoke(root, "status", task)["data"]
            if state["state"] == "completed":
                break
            assert state["state"] not in ("failed", "denied", "cancelled", "unknown"), state
            assert time.monotonic() < until
            time.sleep(.1)
        assert state["text"] == "last-model-reply"
        assert invoke(root, *action)["data"]["id"] == task
    with running_owner(base, root):
        stale = invoke(root, "catalog", "models", "0", "1", snapshot, code=1)
        assert not stale["ok"] and stale["data"]["error"] == "catalog_changed"
        assert read_page(root, "models", last, 1)["models"][0]["model"] == selection
    assert server.calls == [("/v1/chat/completions", selection, "Choose last", False, False)], server.calls
    print("PASS", count, "paged read, last route, repeated ID, stale snapshot and no model tool calls")


def check_page_contract(base):
    # 独立旧宿主只响应本次新身份发来的单页读取。缺字段的旧表不能当作当前可用的项目。
    root, catalog, store, _, _ = prepare(base)
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    with socket.socket(socket.AF_UNIX) as listener:
        name = str(base / "page")
        listener.bind(name)
        listener.listen()
        listener.settimeout(12)
        descriptor = root / "command-server.json"
        descriptor.write_bytes(encode(dict(protocol="dunlin.command.local.v1", socket=name)))
        descriptor.chmod(0o600)
        project = dict(id="proj-0", name="项目", available=False)
        page = dict(projects=[project], snapshot="ticket", next_offset=1, has_more=False)
        for label, response in [
            ("ok", page),
            ("missing", dict(page, projects=[dict(id="proj-0", name="项目")])),
            ("empty", dict(page, projects=[dict(project, id="")])),
            ("bad_flag", dict(page, projects=[dict(project, available=0)])),
            ("private", dict(page, projects=[dict(project, path="private-write")])),
            ("token", dict(page, snapshot="ticket\0tail")),
            ("long_token", dict(page, snapshot="z" * 129)),
            ("old", dict(projects=[project], models=[], providers=[])),
            ("no_progress", dict(page, projects=[], next_offset=0, has_more=True)),
            ("extra", dict(page, options="private-write")),
        ]:
            args = [cli, "--desktop-data", str(root), "catalog", "projects", "0", "1"]
            with subprocess.Popen(args, cwd=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
                with closing(listener.accept()[0]) as peer, peer.makefile("rb") as wire:
                    peer.settimeout(12)
                    call = json.loads(wire.readline())
                    assert call["method"] == "dunlin/command/catalog"
                    assert call["params"] == dict(section="projects", offset=0, limit=1)
                    peer.sendall(encode(dict(jsonrpc="2.0", id=call["id"], result=dict(ok=True, data=response))) + b"\n")
                    stdout, stderr = proc.communicate(timeout=12)
                    assert b"private-write" not in stdout + stderr
                    if label == "ok":
                        assert proc.returncode == 0 and json.loads(stdout) == dict(ok=True, data=page)
                    elif label == "token":
                        # 共享 JSON 解析器在进入分页判断前就拒绝内嵌零字符，不能产生可用游标。
                        assert proc.returncode == 69 and not stdout and b"ticket" not in stderr
                    else:
                        assert proc.returncode == 1, (label, proc.returncode)
                        assert json.loads(stdout) == dict(ok=False, data=dict(error="catalog_invalid_page")), label
        print("PASS public page contract, project availability, malformed or stale owner responses", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="cli-page-") as directory:
        check_page_contract(Path(directory).resolve())
    for size in (132, 1000):
        with tempfile.TemporaryDirectory(prefix="cli-catalog-") as directory, owned_model() as model:
            verify(Path(directory), size, model)
