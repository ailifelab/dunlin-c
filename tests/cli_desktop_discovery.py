"""只对明确选择的已保存服务商读目录，核对租约、错误归因、分页和无配置副作用。"""
import http.server
import json
import os
import sys
from pathlib import Path
import tempfile
import threading

from cli_desktop_controls import I, P, S, data, encode, invoke, prepare, sdk


class Inventory(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        peer = self.server
        peer.calls.append((self.path, self.headers.get("Authorization") is not None))
        status, body = peer.reply
        if body is None:
            if self.path == "/v1/models":
                body = dict(data=[dict(id="a", display_name="首个", context_window=32768,
                                       unexpected="PRIVATE_PROMPT")], has_more=True, last_id="a")
            elif self.path == "/v1/models?after=a":
                body = dict(data=[dict(id="a"), dict(id="b", max_output_tokens=1080)])
            else:
                status, body = 404, {}
        raw = encode(body)
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def check(base, peer):
    root, catalog, store, request, saved = prepare(base)
    provider = dict(id="loop", name="目录", protocolName="chat", authentication="none",
                    endpoint="http://127.0.0.1:{}/v1".format(peer.server_port))
    try:
        before = request("config.list")
        request("config.save", revision=saved["revision"], providers=before["providers"] + [provider],
                models=before["models"])
        snapshot = request("config.list")
        revision = str(snapshot["revision"])
        current = ["--identity", "local", "--revision", revision]
        invoke(root, *current, "discover", "loop", code=69)
        assert peer.calls == []
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    if sys.platform == "darwin":
        # 单独核验写锁已释放但身份尚未绑定的情形，禁止向目录发起请求。
        invoke(root, *current, "discover", "loop", code=69)
        assert peer.calls == []
        sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
        store = sdk.dc_open(os.fsencode(root))
        assert store
        try:
            assert sdk.dc_bind_identity(store, b"local")
        finally:
            sdk.dc_close(store)
    for prefix, arg, code in (
            ([], "loop", 64), (current[:2], "loop", 64), (current[2:], "loop", 64),
            (current + ["--stdin"], "loop", 64), (current + ["--terminal-approval"], "loop", 64),
            (current[:2] + ["--revision", str(saved["revision"])], "loop", 69),
            (["--identity", "another"] + current[2:], "loop", 69),
            (current, "missing", 69), (current, "bad/ID", 64)):
        invoke(root, *prefix, "discover", arg, code=code)
    assert peer.calls == []
    peer.reply = (200, None)
    result = invoke(root, *current, "discover", "loop")
    assert result["identity"] == "local" and result["revision"] == int(revision)
    assert result["providerID"] == "loop" and result["ok"] and result["httpStatus"] == 200
    a, b = result["models"]
    assert (a["id"], a["name"], a["contextLimit"], b["id"], b["outputLimit"]) == ("a", "首个", 32768, "b", 1080)
    assert peer.calls == [("/v1/models", False), ("/v1/models?after=a", False)], peer.calls
    print("PASS explicit identity, revision, lease, provider, two pages, deduplication, public limits")
    peer.reply = (200, {"data": []})
    empty = invoke(root, *current, "discover", "loop")
    assert empty["ok"] and empty["models"] == []
    for status, body, expected in (
        (401, {"message": "PRIVATE_PROMPT"}, "model_inventory_http_error"),
        (403, {"message": "PRIVATE_PROMPT"}, "model_inventory_http_error"),
        (429, {"message": "PRIVATE_PROMPT"}, "model_inventory_http_error"),
        (503, {"message": "PRIVATE_PROMPT"}, "model_inventory_http_error"),
        (200, {"unexpected": "private-route"}, "model_inventory_invalid"),
        (200, {"data": [{"id": "partial"}], "has_more": True}, "model_inventory_invalid_pagination"),
    ):
        peer.reply = status, body
        result = invoke(root, *current, "discover", "loop", code=1)
        assert not result["ok"] and result["httpStatus"] == status and result["error"] == expected
        assert "models" not in result and "partial" not in json.dumps(result)
    peer.reply = (200, {"data": [dict(id="back")]})
    assert invoke(root, *current, "discover", "loop")["models"][0]["id"] == "back"
    assert peer.calls[2:] == [("/v1/models", False)] * 8
    store = sdk.dc_open(os.fsencode(root))
    assert store
    try:
        assert data(sdk.dc_workspace_request(store, encode(dict(op="config.list")))) == snapshot
    finally:
        sdk.dc_close(store)
    print("PASS empty, 401/403/429/503, malformed, missing cursor, recovery, same registry and revision")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="discover-") as folder:
        with http.server.HTTPServer(("127.0.0.1", 0), Inventory) as server:
            server.calls = []
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                check(Path(folder), server)
            finally:
                server.shutdown()
                worker.join()
