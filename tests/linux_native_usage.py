"""Read live model usage and a provider balance through the installed GTK client."""
from contextlib import contextmanager
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import ssl
import subprocess
import sys
import threading
import time

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib


PROMPT = "Owned GTK token fixture"
REPLY = "Owned GTK token fixture completed"
TRACE_TOTAL = "共 1049 Token"
SECRET = "owned-usage-fixture-key"
ROUTE = "fixture-balance"


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if (self.path != "/v1/chat/completions" or not body.get("stream")
                or body["messages"][-1].get("content") != PROMPT):
            self.server.errors.append("unexpected model request")
            self.send_error(400)
            return
        self.server.calls.append("model")
        frames = [
            {"choices": [{"index": 0, "delta": {"role": "assistant", "content": REPLY},
                          "finish_reason": None}]},
            {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
            {"choices": [], "usage": {"prompt_tokens": 1024, "completion_tokens": 25,
                                      "total_tokens": 1049}},
        ]
        events = [b"data: " + json.dumps(frame).encode() + b"\n\n" for frame in frames]
        remainder = b"".join(events[1:]) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(events[0]) + len(remainder)))
        self.end_headers()
        self.wfile.write(events[0])
        self.wfile.flush()
        if self.server.release.wait(22):
            self.wfile.write(remainder)

    def do_GET(self):
        if (self.path != "/user/balance" or self.headers.get("Host") != "api.deepseek.com"
                or self.headers.get("Authorization") != "Bearer " + SECRET):
            self.server.errors.append("unexpected quota request")
            self.send_error(401)
            return
        self.server.calls.append("quota")
        amount = "0.2500" if len(self.server.calls) == 1 else "0.0000"
        reply = json.dumps(dict(is_available=True, balance_infos=[
            dict(currency="CNY", total_balance=amount)
        ])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


P, S = C.c_void_p, C.c_char_p


def load_sdk(path):
    sdk = C.CDLL(path)
    for name, arguments, result in [
        ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
        ("dc_open", [S], P), ("dc_close", [P], None),
        ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
        ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_free", [P], None),
    ]:
        function = getattr(sdk, name)
        function.argtypes, function.restype = arguments, result
    return sdk


def take(sdk, raw):
    assert raw
    try:
        reply = json.loads(C.string_at(raw))
        assert reply["ok"], reply
        return reply.get("data")
    finally:
        sdk.dc_free(raw)


def seed(sdk, data, peer):
    data.mkdir(mode=0o700)
    directory = os.fsencode(data)
    catalog = sdk.dc_identity_open(directory)
    assert catalog
    sdk.dc_identity_close(catalog)
    store = sdk.dc_open(directory)
    assert store
    try:
        endpoint = "http://127.0.0.1:{}/v1".format(peer.server_port)
        model = dict(id="usage-model", name="Owned local test model", endpoint=endpoint,
                     protocolName="chat", authentication="none", model="owned-model", maxOutput=128)
        quota = dict(id=ROUTE, routeID=ROUTE, name="Owned DeepSeek wallet",
                     endpoint="https://api.deepseek.com/v1", protocolName="chat",
                     authentication="bearer", credentialID=ROUTE, credentialRevision=1)
        local = dict(id="fixture-no-quota", routeID="fixture-no-quota", name="Owned local route",
                     endpoint=endpoint, protocolName="chat", authentication="none")
        assert sdk.dc_add_chat(store, b"fixture-usage", b"Owned usage chat", b"")
        prefs = [dict(op="config.save", revision=0, models=[model], providers=[quota, local]),
                 dict(op="chats.update", id="fixture-usage", field="model", value="usage-model"),
                 dict(op="trace.config", enabled=True, capture=False)]
        for request in prefs:
            take(sdk, sdk.dc_workspace_request(store, json.dumps(request).encode()))
    finally:
        sdk.dc_close(store)


class NativeDriver:
    def __init__(self, process, peers):
        self.process = process
        self.peers = peers

    @staticmethod
    def walk(node):
        yield node
        for index in range(node.get_child_count()):
            child = node.get_child_at_index(index)
            if child:
                yield from NativeDriver.walk(child)

    def nodes(self):
        desktop = Atspi.get_desktop(0)
        for index in range(desktop.get_child_count()):
            root = desktop.get_child_at_index(index)
            if root and root.get_process_id() == self.process.pid:
                return [node for node in self.walk(root)
                        if node.get_state_set().contains(Atspi.StateType.SHOWING)]
        return []

    def names(self):
        return [node.get_name() for node in self.nodes() if node.get_name()]

    def wait(self, description, query):
        deadline = time.monotonic() + 16
        while time.monotonic() < deadline:
            assert self.process.poll() is None, self.process.returncode
            assert not any(peer.errors for peer in self.peers)
            try:
                result = query()
            except GLib.Error as error:
                if "does not exist" not in error.message:
                    raise
                result = None
            if result:
                return result
            time.sleep(0.1)
        raise AssertionError((description, self.names()))

    def named(self, label):
        return self.wait(label, lambda: next((node for node in self.nodes()
                                              if node.get_name() == label), None))

    def click(self, label):
        node = self.named(label)
        if node.get_role() == Atspi.Role.PAGE_TAB:
            selection = node.get_parent().get_selection_iface()
            if selection and selection.select_child(node.get_index_in_parent()):
                return
        elif node.get_n_actions() and node.do_action(0):
            return
        rect = node.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
        assert rect.width > 0 and rect.height > 0, label
        subprocess.run(["xdotool", "mousemove", str(rect.x + rect.width // 2),
                        str(rect.y + rect.height // 2), "click", "1"], check=True, timeout=5)

    def text(self, *pieces):
        return self.wait(pieces, lambda: next((name for name in self.names()
                                              if all(piece in name for piece in pieces)), None))

    def enter(self, value):
        def entry():
            return next((node for node in self.nodes()
                         if node.get_role() == Atspi.Role.TEXT
                         and node.get_state_set().contains(Atspi.StateType.EDITABLE)), None)
        assert self.wait("chat entry", entry).get_editable_text_iface().set_text_contents(value)

    def open_chat(self):
        def select():
            for node in self.nodes():
                if node.get_role() != Atspi.Role.TREE_TABLE:
                    continue
                table = node.get_table_iface()
                for row in range(table.get_n_rows()):
                    cell = table.get_accessible_at(row, 0)
                    if cell and cell.get_name() == "Owned usage chat":
                        return table.add_row_selection(row)
            return False
        self.wait("select seeded chat", select)
        self.wait("opened seeded chat", lambda: any(
            node.get_role() == Atspi.Role.LABEL and node.get_name() == "Owned usage chat"
            for node in self.nodes()))

    def open_trace(self):
        self.click("Agent 协作")
        self.click("模型轨迹")

    def open_wallet(self):
        self.click("设置…")
        self.click("服务商")
        self.named("Owned DeepSeek wallet")
        self.named("Owned local route")
        self.wait("one supported quota action", lambda: self.names().count("刷新额度") == 1)


@contextmanager
def native(app, data, log, peers):
    env = dict(os.environ, GDK_BACKEND="x11", NO_AT_BRIDGE="0", GTK_MODULES="gail:atk-bridge")
    with log.open("wb") as stream:
        process = subprocess.Popen([app, "--data-dir", str(data)], env=env, stdout=stream, stderr=stream)
        try:
            yield NativeDriver(process, peers)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=3)


def set_secret(vault_path, directory, value):
    class Vault(C.Structure):
        _fields_ = [("service", S), ("directory", S), ("status", C.c_long)]
    driver = C.CDLL(vault_path)
    driver.dc_linux_vault_save.argtypes = [C.POINTER(Vault), S, S]
    driver.dc_linux_vault_save.restype = C.c_int
    vault = Vault(b"org.dunlin.Copilot.Provider", os.fsencode(directory), 0)
    result = driver.dc_linux_vault_save(C.byref(vault), ROUTE.encode(),
                                       value.encode() if value else None)
    assert result, vault.status


def traces(sdk, directory):
    return take(sdk, sdk.dc_read_view(os.fsencode(directory),
                                    b'{"op":"trace.segments","chat":"fixture-usage"}'))["items"]


def main():
    data, sdk_path, application, vault_path, cert, key = sys.argv[1:7]
    data = Path(data)
    sdk = load_sdk(sdk_path)
    Atspi.init()
    with Server(("127.0.0.1", 0), Peer) as model, Server(("127.0.0.1", 443), Peer) as quota:
        for peer in (model, quota):
            peer.calls, peer.errors = [], []
        model.release = threading.Event()
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        quota.socket = context.wrap_socket(quota.socket, server_side=True)
        for peer in (model, quota):
            threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            seed(sdk, data, model)
            with native(application, data, data.parent / "native-first.log", (model, quota)) as ui:
                ui.open_chat()
                ui.enter(PROMPT)
                ui.click("发送")
                ui.wait("model request in progress", lambda: model.calls == ["model"])
                ui.open_trace()
                ui.text("recording", "未报告 Token 用量")
                model.release.set()
                ui.text("completed", TRACE_TOTAL, "输入 1024 Token", "输出 25 Token")
                assert traces(sdk, data)[0]["usage"] == dict(
                    inputTokens=1024, outputTokens=25, totalTokens=1049, partial=False)
                print("PASS native GTK watched the open trajectory update using the actual SSE receipt", flush=True)

                ui.open_wallet()
                ui.named("额度暂不可用")
                assert not quota.calls
                set_secret(vault_path, data, SECRET)
                ui.click("刷新额度")
                ui.text("CNY", "0.2500")
                assert quota.calls == ["quota"]
                print("PASS native GTK read the isolated GNOME Keyring and rendered the HTTPS balance", flush=True)

            with native(application, data, data.parent / "native-restart.log", (model, quota)) as ui:
                ui.open_chat()
                ui.open_trace()
                ui.text("completed", TRACE_TOTAL, "输入 1024 Token", "输出 25 Token")
                assert model.calls == ["model"]
                ui.open_wallet()
                ui.text("CNY", "0.0000")
                assert quota.calls == ["quota", "quota"]
                set_secret(vault_path, data, None)
                ui.click("刷新额度")
                ui.named("额度暂不可用")
                assert quota.calls == ["quota", "quota"]
                print("PASS cold relaunch retained model counts, displayed real zero and suppressed a query after keyring removal")
            assert not model.errors and not quota.errors
        finally:
            model.release.set()
            model.shutdown()
            quota.shutdown()


if __name__ == "__main__":
    main()
