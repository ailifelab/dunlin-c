"""让真实 Copilot 窗口持有写租约，复用命令宿主的同一组行为断言。"""
from contextlib import contextmanager
import http.server
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import threading
import time

import cli_desktop_credentials as credentials
import cli_desktop_delivery as delivery
import cli_desktop_inbox as inbox
import cli_desktop_saved_permissions as saved_permissions
import cli_desktop_dialog as dialog
import cli_desktop_turn_inputs as turn_inputs
from cli_desktop_controls import cli, data, encode, sdk

apple = sys.platform == "darwin"
app = Path(sys.argv[3]).resolve(strict=True)
macbin = app / "Contents/MacOS/Dunlin Copilot"
evidence = Path(sys.argv[4]).resolve(strict=True)
assert evidence.is_dir()
if apple:
    own_quit = Path(sys.argv[5]).resolve(strict=True)
    assert own_quit.name == "own-quit" and macbin.is_file()
    subprocess.run(["codesign", "--verify", "--strict", "--deep", str(app)], check=True)
else:
    assert os.environ["Q21_ISOLATED_KEYRING"] == os.environ["DBUS_SESSION_BUS_ADDRESS"]
    assert os.environ["DISPLAY"] and os.environ["GDK_BACKEND"] == "x11"
    assert app.name == "dunlin-copilot"
serial = 0


def window(owned):
    found = subprocess.run(["xdotool", "search", "--onlyvisible", "--pid", str(owned.pid)],
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=3)
    for item in found.stdout.split():
        if item.isdigit():
            size = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", item], timeout=3)
            values = dict(s.split("=", 1) for s in size.decode().splitlines() if "=" in s)
            if int(values.get("WIDTH", 0)) >= 600 and int(values.get("HEIGHT", 0)) >= 380:
                return item.decode()
    return None


@contextmanager
def graphical_owner(base, root):
    global serial
    serial += 1
    assert root == base / "profiles" and base.name.startswith("dl-bridge-")
    path = str(macbin if apple else app)
    command = [path, "--data-dir", str(root)]
    if apple:
        command += ["-AppleLanguages", "(zh-Hans)", "-ApplePersistenceIgnoreState", "YES", "-NSQuitAlwaysKeepsWindows", "NO"]
    env = dict(os.environ, NO_PROXY="localhost,127.0.0.1,::1", no_proxy="localhost,127.0.0.1,::1")
    if not apple:
        env["G_MESSAGES_DEBUG"] = "DunlinWindow"
    for name in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
        env.pop(name, None)
    with (base / ("window-%d.log" % serial)).open("xb") as f:
        with subprocess.Popen(command, cwd=base, env=env, stdin=subprocess.DEVNULL,
                              stdout=f, stderr=subprocess.STDOUT) as proc:
            try:
                deadline = time.monotonic() + 28
                while time.monotonic() < deadline:
                    assert proc.poll() is None, ("window exited", proc.returncode)
                    if (root / "command-server.json").is_file() and (apple or window(proc)):
                        ready = subprocess.run([cli, "--desktop-data", str(root), "--identity", "local", "--json", "catalog"],
                                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=4)
                        if not ready.returncode:
                            break
                    time.sleep(.15)
                else:
                    raise AssertionError(("GUI owner unavailable", serial))
                print("window", serial, "ready", flush=True)
                yield proc
                assert proc.poll() is None
                if apple:
                    subprocess.run([str(own_quit), str(proc.pid), str(app), str(root)], check=True, timeout=10)
                else:
                    visible = window(proc)
                    assert visible, "no visible GTK main window"
                    capture = evidence / ("window-%d.png" % serial)
                    grab = """import gi,sys
gi.require_version('Gdk','3.0')
gi.require_version('GdkX11','3.0')
from gi.repository import Gdk,GdkX11
Gdk.init([])
window=GdkX11.X11Window.foreign_new_for_display(Gdk.Display.get_default(),int(sys.argv[1]))
image=Gdk.pixbuf_get_from_window(window,0,0,window.get_width(),window.get_height())
assert image and image.savev(sys.argv[2],'png',[],[])
"""
                    subprocess.run(["/usr/bin/python3", "-B", "-c", grab, visible, str(capture)], check=True, timeout=12)
                    assert capture.stat().st_size > 4000
                    subprocess.run(["xdotool", "windowactivate", "--sync", visible], timeout=5, check=True)
                    active = subprocess.check_output(["xdotool", "getactivewindow"], timeout=3).decode().strip()
                    assert active == visible, ("focus", active, visible)
                    print("Alt+F4", active, flush=True)
                    # 留足窗口管理器区分组合键按下与释放的间隔。只发一次，且下方核对收到了关闭事件。
                    subprocess.run(["xdotool", "key", "--clearmodifiers", "--delay", "100", "alt+F4"], timeout=5, check=True)
                try:
                    assert proc.wait(timeout=14) == 0
                except subprocess.TimeoutExpired:
                    if not apple:
                        subprocess.run(["xdotool", "getactivewindow", "getwindowname"], timeout=4)
                        ids = subprocess.run(["xdotool", "search", "--onlyvisible", "--pid", str(proc.pid)],
                                             stdout=subprocess.PIPE, timeout=4).stdout.split()
                        for item in ids:
                            if item.isdigit():
                                subprocess.run(["xdotool", "getwindowname", item], timeout=4)
                                subprocess.run(["/usr/bin/python3", "-B", "-c", grab, item, str(
                                    evidence / ("stalled-%d-%s.png" % (serial, item.decode())))], timeout=8)
                        subprocess.run(["ps", "-L", "-p", str(proc.pid), "-o", "tid,stat,wchan,comm"], timeout=4)
                        print("still open", window(proc), "expected", visible,
                              "descriptor", (root / "command-server.json").exists(), flush=True)
                    raise
            finally:
                if not apple:
                    for line in Path(f.name).read_bytes().splitlines():
                        if b"DunlinWindow-DEBUG" in line:
                            credentials.safe(line)
                            print(line.decode("utf-8", "replace"), flush=True)
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=6)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=5)
        f.flush()
        raw = Path(f.name).read_bytes()
        credentials.safe(raw)
        if not apple:
            assert b"delete event busy=" in raw and b"window owner stopped" in raw
        assert not any(v in raw for v in (b"Segmentation fault", b"AddressSanitizer:", b"assertion failed", b"GLib-CRITICAL"))
    print("window", serial, "closed normally", flush=True)


def signed_trial(base, server):
    # 只有显式点名的签名应用轮次才接触系统钥匙串。此处是刚生成的空根，
    # 新引用由产品随机生成。失败清理仍须匹配本轮唯一服务商和回环端口。
    assert apple and Path(cli) == app / "Contents/MacOS/dunlin"
    assert not list(base.iterdir()) and base.parent == Path("/private/tmp")
    root = base / "profiles"
    try:
        credentials.exercise(base, server, "signed", owner=lambda r: graphical_owner(base, r))
    except Exception:
        if root.exists():
            state = data(sdk.dc_read_view(os.fsencode(root), encode(dict(op="config.list"))))
            if len(state.get("providers", [])) == 1:
                url = "http://127.0.0.1:%d/v1" % server.server_port
                credentials.delete_trial_key(root, state["revision"], url, True)
                print("PASS removed newly created synthetic credential on failure", flush=True)
        raise


def scenario(name):
    with tempfile.TemporaryDirectory(prefix="dl-bridge-") as tmp:
        base = Path(tmp).resolve()
        handler = dict(inbox=inbox.Peer, delivery=delivery.LocalPeer, keys=credentials.Local,
                       signed=credentials.Local, policy=saved_permissions.Peer, dialog=dialog.Peer,
                       turn=turn_inputs.Peer)[name]
        with http.server.HTTPServer(("127.0.0.1", 0), handler) as server:
            server.calls, server.fail, server.status = [], False, 200
            server.started, server.release = threading.Event(), threading.Event()
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                print("RUN", name, platform.system(), flush=True)
                if name == "signed":
                    signed_trial(base, server)
                elif name == "policy":
                    saved_permissions.exercise(base, server, running_owner=graphical_owner)
                elif name == "dialog":
                    dialog.exercise(base, server, owner=graphical_owner)
                elif name == "turn":
                    turn_inputs.exercise(base, server, owner=graphical_owner)
                elif name == "keys":
                    credentials.exercise(base, server, "none" if apple else "secret",
                                         owner=lambda root: graphical_owner(base, root))
                elif name == "inbox":
                    inbox.exercise(base, server, running_owner=graphical_owner)
                else:
                    delivery.exercise(base, server, running_owner=graphical_owner)
            finally:
                server.release.set()
                server.shutdown()
                thread.join(timeout=5)
    print("PASS", name, "Copilot window", flush=True)


if __name__ == "__main__":
    choices = sys.argv[6 if apple else 5:] or ["keys", "inbox", "delivery"]
    failures = []
    for name in choices:
        try:
            scenario(name)
        except Exception:
            import traceback
            traceback.print_exc()
            failures.append(name)
    print("windows", serial, "failed", failures, flush=True)
    sys.exit(int(bool(failures)))
