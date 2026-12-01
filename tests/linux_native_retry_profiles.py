"""Exercise the installed GTK provider retry picker and its live Command owner."""
import collections
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib


app, command, library = sys.argv[1:]
sdk = C.CDLL(library)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_request", [P, S], P),
    ("dc_identity_close", [P], None), ("dc_open", [S], P),
    ("dc_workspace_request", [P, S], P), ("dc_close", [P], None),
    ("dc_read_view", [S, S], P), ("dc_free", [P], None),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def take(raw):
    assert raw
    try:
        result = json.loads(C.string_at(raw))
        assert result.get("ok"), result
        return result["data"]
    finally:
        sdk.dc_free(raw)


counts = collections.Counter()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = next(row["content"] for row in reversed(request["messages"]) if row["role"] == "user")
        counts[prompt] += 1
        if counts[prompt] == 1:
            self.send_error(403)
            return
        message = dict(role="assistant", content="INSTALLED_RETRY_RESULT")
        if request.get("stream"):
            first = dict(choices=[dict(index=0, delta=message, finish_reason=None)])
            last = dict(choices=[dict(index=0, delta={}, finish_reason="stop")])
            wire = ("data: " + json.dumps(first) + "\n\ndata: " + json.dumps(last) +
                    "\n\ndata: [DONE]\n\n").encode()
        else:
            wire = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason="stop")])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(wire)))
        self.end_headers()
        self.wfile.write(wire)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def walk(node):
    yield node
    for i in range(node.get_child_count()):
        child = node.get_child_at_index(i)
        if child:
            yield from walk(child)


class InstalledClient:
    def __init__(self, scratch, root, identity):
        self.root, self.identity = root, identity
        self.env = dict(os.environ, GDK_BACKEND="x11", NO_AT_BRIDGE="0",
                        GTK_MODULES="gail:atk-bridge", XDG_DATA_HOME=str(scratch / "data"),
                        XDG_CONFIG_HOME=str(scratch / "config"), XDG_CACHE_HOME=str(scratch / "cache"))
        self.log_path = scratch / "gtk.log"
        self.process = None

    def start(self):
        with self.log_path.open("ab") as log:
            self.process = subprocess.Popen([app, "--data-dir", str(self.root)], env=self.env,
                                            stdout=log, stderr=log)
        self.wait("installed Command owner", lambda: self.cli("catalog", pending=True))

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)

    def nodes(self, root=None):
        if root is not None:
            return walk(root)
        desktop = Atspi.get_desktop(0)
        for i in range(desktop.get_child_count()):
            current = desktop.get_child_at_index(i)
            if current and current.get_process_id() == self.process.pid:
                return walk(current)
        return ()

    def wait(self, label, probe):
        deadline = time.monotonic() + 22
        while time.monotonic() < deadline:
            assert self.process.poll() is None, (label, self.log_path.read_text(errors="replace")[-3000:])
            result = probe()
            if result:
                return result
            time.sleep(.1)
        windows = subprocess.run(["xdotool", "search", "--onlyvisible", "--pid", str(self.process.pid),
                                  "getwindowname", "%@"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 env=self.env, universal_newlines=True, timeout=5)
        try:
            names = [(node.get_name(), node.get_role_name()) for node in self.nodes()]
        except GLib.Error as error:
            names = str(error)
        raise AssertionError((label, windows.stdout, names, self.log_path.read_text(errors="replace")[-1500:]))

    def named(self, name, root=None, action=False):
        return next((node for node in self.nodes(root) if node.get_name() == name and
                     node.get_state_set().contains(Atspi.StateType.SHOWING) and
                     (not action or node.get_n_actions())), None)

    def click(self, label, root=None):
        button = self.wait(label, lambda: self.named(label, root, action=True))
        bounds = button.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
        assert bounds.width > 0 and bounds.height > 0
        subprocess.run(["xdotool", "mousemove", str(bounds.x + bounds.width // 2),
                        str(bounds.y + bounds.height // 2), "click", "1"], env=self.env, check=True, timeout=5)

    def editor(self):
        self.click("编辑")
        return self.wait("service provider editor", lambda: next(
            (node for node in self.nodes() if node.get_name() == "编辑服务商"), None))

    def settings(self):
        self.click("设置…")
        self.click("服务商")

    def provider(self):
        payload = b'{"op":"config.list"}'
        return take(sdk.dc_read_view(os.fsencode(self.identity), payload))["providers"][0]

    def cli(self, *args, pending=False):
        result = subprocess.run([command, "--desktop-data", str(self.root), *args], env=self.env,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=8)
        if pending and result.returncode:
            return None
        assert result.returncode == 0, (args, result.stdout, result.stderr)
        return json.loads(result.stdout)["data"]

    def task(self, prompt):
        task_id = self.cli("start", "fixture-route", "fixture-model", prompt, prompt)["id"]

        def terminal():
            row = self.cli("status", task_id)
            return row if row["state"] in ("completed", "failed", "unknown", "cancelled") else None

        return self.wait("request settles in installed GTK owner", terminal)


def picker(client, dialog):
    node = client.wait("model retry selector", lambda: client.named("模型请求重试", dialog))
    assert node.get_role() == Atspi.Role.COMBO_BOX
    selection = node.get_selection_iface()
    assert selection
    return selection


with tempfile.TemporaryDirectory(prefix="dunlin-native-retry-") as directory, \
        Server(("127.0.0.1", 0), Peer) as server:
    folder = Path(directory)
    root = folder / "state"
    root.mkdir(mode=0o700)
    identities = sdk.dc_identity_open(os.fsencode(root))
    assert identities
    try:
        identity = Path(next(row["directory"] for row in take(
            sdk.dc_identity_request(identities, b'{"op":"list"}')) if row["selected"]))
    finally:
        sdk.dc_identity_close(identities)
    structured = dict(mode="normal", maxRetries=2, retryableCodes=["SERVER"],
                      backoff=dict(initialDelayMs=30, maxDelayMs=45, jitterRatio=0))
    common = dict(endpoint="http://127.0.0.1:{}/v1".format(server.server_port),
                  protocolName="chat", authentication="none")
    provider = dict(common, id="fixture", name="Fixture", routeID="fixture-route", retryPolicy=structured)
    model = dict(common, id="fixture-profile", providerID="fixture", model="fixture-model",
                 name="Fixture model", maxOutput=256)
    store = sdk.dc_open(os.fsencode(identity))
    assert store
    try:
        setup = dict(op="config.save", revision=0, providers=[provider], models=[model])
        take(sdk.dc_workspace_request(store, json.dumps(setup).encode()))
    finally:
        sdk.dc_close(store)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    Atspi.init()
    client = InstalledClient(folder, root, identity)
    try:
        client.start()
        client.settings()
        editor = client.editor()
        control = picker(client, editor)
        assert control.get_selected_child(0).get_name() == "有限重试"
        entry = next(node for node in walk(editor) if node.get_role() == Atspi.Role.TEXT and
                     Atspi.Text.get_text(node.get_text_iface(), 0, -1) == "Fixture")
        assert entry.get_editable_text_iface().set_text_contents("Renamed fixture")
        client.click("保存", editor)
        client.wait("renamed provider saves", lambda: client.provider()["name"] == "Renamed fixture")
        assert client.provider()["retryPolicy"] == structured
        editor = client.editor()
        assert picker(client, editor).select_child(2)
        client.click("保存", editor)
        client.wait("always saved", lambda: client.provider().get("retryPolicy") == {"mode": "always"})
        print("PASS installed GTK preserves structured retry settings and saves explicit always mode", flush=True)
        client.stop()
        client.start()
        client.settings()
        editor = client.editor()
        assert picker(client, editor).get_selected_child(0).get_name() == "重试至回合期限"
        client.click("取消", editor)
        reply = client.task("installed-always")
        assert reply["state"] == "completed" and reply["text"] == "INSTALLED_RETRY_RESULT", reply
        assert counts["installed-always"] == 2, counts
        client.settings()
        editor = client.editor()
        assert picker(client, editor).select_child(0)
        client.click("保存", editor)
        client.wait("retry disabled", lambda: "retryPolicy" not in client.provider())
        reply = client.task("installed-off")
        assert reply["state"] == "failed" and counts["installed-off"] == 1, (reply, counts)
        print("PASS restarted installed GTK owner retries once through Command and honours disabling retry")
    finally:
        client.stop()
        server.shutdown()
        worker.join(3)
