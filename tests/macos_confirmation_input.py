"""复测 Command 对访客、删除凭据、逐条停用的前台确认。只能使用无系统凭据或管理员入口的测试宿主。"""
from contextlib import closing
import ctypes as C
import fcntl
import json
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import tempfile
import termios
import time

if not __debug__ or sys.platform != "darwin":
    raise SystemExit("请在 macOS 上启用断言运行")
root = Path(__file__).resolve().parents[1]
workspace = root / "build/macos-acceptance"
assert (workspace / ".dunlin-acceptance").read_text().strip() == "DunlinCopilot-Acceptance-v1"
assert workspace.resolve() == workspace and (workspace / "isolated").resolve() == workspace / "isolated"


def build_and_test():
    # 复用工程已构建的 C 核心。重编终端和语言表，不链接实际凭据适配器或打包应用。
    core = root / "build/desktop/xcode-Debug"
    native = root / "build/native-deps/macos26"
    media = root / "build/native-deps/media-current"
    libs = [core / ("libdunlin" + name + ".a") for name in ("", "-kernel", "-desktop")]
    libs.extend([native / "lib/libjson-c.a", media / "lib/libcurl.a", native / "lib/libssl.a", native / "lib/libcrypto.a"])
    frameworks = "Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics"
    link = [word for framework in frameworks.split() for word in ("-framework", framework)]
    link.extend("-ledit -lsqlite3 -lxml2 -liconv -lz -lm".split())
    cc = ["/usr/bin/xcrun", "clang", "-mmacosx-version-min=26.0", "-std=c11", "-Wall", "-Wextra", "-Werror"]
    with tempfile.TemporaryDirectory(prefix="approval-tools-", dir=workspace / "isolated") as tmp:
        temp = Path(tmp)
        env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=tmp, CFFIXED_USER_HOME=tmp, TMPDIR=tmp,
                   XDG_DATA_HOME=tmp, XDG_CONFIG_HOME=tmp, CLANG_MODULE_CACHE_PATH=str(temp / "cache"),
                   LANG="en_US.UTF-8", LC_ALL="en_US.UTF-8", DUNLIN_LANGUAGE="en")
        def run(*args):
            subprocess.run(args, cwd=root, env=env, stdin=subprocess.DEVNULL, check=True, timeout=90)
        run(sys.executable, "-B", "scripts/compile-macos-languages.py", temp / "dunlin_languages.inc")
        sources = [root / "dunlin-command/src" / (name + ".c") for name in
                   ("main", "policy", "input", "view", "desktop_owner", "desktop_providers")]
        executable, sdk = temp / "command", temp / "fixture.dylib"
        run(*cc, "-D_DARWIN_C_SOURCE", "-DDUNLIN_CLI_DESKTOP_SDK", "-DDUNLIN_CLI_LANGUAGES",
            "-DAuthorizationCreate=fixture_admin", "-DAuthorizationCopyRights=fixture_rights",
            "-DAuthorizationFree=fixture_free", "-Iinclude", "-I", temp, "-I", native / "include",
            "-I", media / "include", *sources, "modules/terminal_display/display.c", "modules/desktop_language/macos.c",
            "tests/macos_confirmation_host.c", *libs, *link, "-o", executable)
        symbols = ("identity_open identity_close identity_request guest_manage open close bind_identity free "
                   "add_chat workspace_request read_identity_view remote_account_record")
        run(*cc, "-dynamiclib", *("-Wl,-u,_dc_" + name for name in symbols.split()), *libs, *link, "-o", sdk)
        run(sys.executable, "-B", Path(__file__).resolve(), executable, sdk)


if __name__ == "__main__" and len(sys.argv) == 1:
    build_and_test()
    raise SystemExit()

cmd, library = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
for path in (cmd, library):
    symbols = subprocess.check_output(["/usr/bin/nm", "-gu", path], text=True)
    assert not re.findall(r"_(?:SecItem\w+|SecKeychain\w+|SecTask\w+|.*LAContext|Authorization\w+)\b", symbols)
assert all(x in cmd.read_bytes() for x in (b"ADMIN_DENIED", b"DELETE_%c", b"FIXTURE_IMPORT_CALLED"))
print("PASS test binaries do not import keychain, administrator or biometric authentication functions")
from cli_desktop_grants import Fixture, chats, issue, sdk, data, encode, P, S, I


def foreground():
    os.setsid()
    fcntl.ioctl(0, termios.TIOCSCTTY, 0)


def interact(f, args, choices, queued=b"", language="en", *, split=False, disable=0):
    master, slave = os.openpty()
    other = output = -1
    screen = bytearray()
    try:
        if split:
            other, output = os.openpty()
        if disable:
            attr = termios.tcgetattr(slave)
            attr[3] &= ~disable
            termios.tcsetattr(slave, termios.TCSANOW, attr)
        if queued:
            os.write(master, queued)
        with subprocess.Popen(f.command(args, "local"), stdin=slave, stderr=output if split else slave,
                              stdout=subprocess.PIPE,
                              env=dict(f.env, DUNLIN_LANGUAGE=language), cwd=f.base, preexec_fn=foreground) as proc:
            os.close(slave)
            slave = -1
            try:
                until = time.monotonic() + 10
                # 同时排空终端和标准输出，避免 Darwin 退出时等待控制终端的未读回显。
                fds = {master, proc.stdout.fileno()}
                if split:
                    os.close(output)
                    output = -1
                    fds.add(other)
                response = bytearray()
                pos = 0
                choices = list(choices)
                while fds:
                    assert time.monotonic() < until, (args[:4], bytes(screen[-145:]))
                    for fd in select.select(list(fds), [], [], .15)[0]:
                        chunk = os.read(fd, 8192)
                        if not chunk:
                            fds.discard(fd)
                        elif fd != proc.stdout.fileno():
                            screen.extend(chunk)
                        else:
                            response.extend(chunk)
                    if choices and choices[0][0] in screen[pos:]:
                        _, answer = choices.pop(0)
                        pos = len(screen)
                        # 给预先排队的答案留出被旧版误用的机会，新版必须仍在等待。
                        if not select.select([proc.stdout], [], [], .13)[0] and proc.poll() is None:
                            os.write(master, answer)
                rc = proc.wait(timeout=3)
                assert not choices, (args[:4], choices, bytes(screen[-110:]))
                assert b"PRIVATE-" not in screen + response and b"ckdddd" not in screen + response
                return rc, json.loads(response), bytes(screen)
            finally:
                for fd in (master, other):
                    if fd != -1:
                        os.close(fd)
                master = other = -1
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=4)
    finally:
        for fd in (master, slave, other, output):
            if fd != -1:
                os.close(fd)


def guest_fixture(f):
    verify = C.CFUNCTYPE(I, P)
    sdk.dc_guest_manage.argtypes = [P, S, S, C.c_int64, S, I, verify, P]
    sdk.dc_guest_manage.restype = P
    catalog = sdk.dc_identity_open(os.fsencode(f.root))
    assert catalog
    try:
        # 只建本次隔离目录的测试行，不调用产品的管理员授权入口。
        reply = sdk.dc_guest_manage(catalog, b"create", b"", 0, b"Example", 0,
                                    verify(lambda ctx: int(ctx == catalog)), catalog)
        assert reply
        try:
            assert json.loads(C.string_at(reply))["ok"]
        finally:
            sdk.dc_free(reply)
    finally:
        sdk.dc_identity_close(catalog)
    guest, = [r for r in f.call("identity-list")["identities"] if r["kind"] == "guest"]
    return guest


def setup(f):
    assert f.call("identity-init")["identity"] == "local"
    entry = dict(endpoint="http://127.0.0.1:39721/v1", protocolName="chat", authentication="bearer", credentialRevision=1)
    with f.writer() as (_, store):
        data(sdk.dc_workspace_request(store, encode(dict(
            op="config.save", revision=0, providers=[dict(entry, id="p", name="sample", credentialID="ck" + "d"*32)],
            models=[dict(entry, id="solo", name="independent", model="wire", maxOutput=256, credentialID="ck" + "e"*32)]))))
        chats(store)
        for lease in ("first", "second", "third", "fourth", "keep-a", "keep-b"):
            issue(store, lease)
    with f.writer():
        pass
    return guest_fixture(f)


def check(f, guest):
    failures = []
    def expect(name, succeeded, **details):
        print("PASS" if succeeded else "FAIL", name, details, flush=True)
        if not succeeded:
            failures.append(name)
    before = f.call("identity-list")
    for op in ("add", "rename", "promote"):
        args = (["identity-guest-add", "Test"] if op == "add" else
                ["--revision", guest["guestRevision"], "identity-guest-" + op, guest["id"], "Test"])
        for pre, answer, count in ((b"y\n", b"n\n", 0), (b"", b"yes\n", 1)):
            rc, _, ui = interact(f, args, [(b"[y/N]", answer)], queued=pre)
            seen = ui.count(b"ADMIN_DENIED")
            expect("A03 " + op, seen == count and rc != 0 and before == f.call("identity-list"),
                   queued=bool(pre), admin_calls=seen)
    for cmd_name, owner, mark in (("provider-key-delete", "p", b"DELETE_d"), ("model-key-delete", "solo", b"DELETE_e")):
        args = ["--revision", 1, cmd_name, owner]
        for pre, answer, count in ((b"yes\n", b"n\n", 0), (b"", b"y\n", 1)):
            rc, obj, ui = interact(f, args, [(b"[y/N]", answer)], queued=pre)
            seen = ui.count(mark)
            expect("E07 " + cmd_name, seen == count == ui.count(b"DELETE_") and
                   (rc == 0) == bool(count) == bool(obj.get("deleted")), queued=bool(pre), delete_calls=seen)
    for ids, answers, wanted in [(("first", "second"), (b"stop\nstop\n", b"cancel\n"), [1, 0]),
                                  (("third", "fourth"), (b"stop\n", b"stop\n"), [1, 1])]:
        args = ["grant-revoke-batch", "local", "a", ids[0], 0, "local", "a", ids[1], 0]
        rc, obj, ui = interact(f, args, [(b"Type stop to confirm", word) for word in answers])
        actual = [len(f.view("grants.platform.attempts", id=k)) for k in ids]
        expect("B11 " + str(ids), rc == 0 and actual == wanted and obj["remaining"] == 2 - sum(wanted)
               and bool(obj["stopped"]) == (wanted[1] == 0) and len(obj["results"]) == sum(wanted)
               and ui.count(b"Type stop to confirm") == 2, attempts=actual, expected=wanted)
    for answer in (b"yes\x00x\n", b"y" * 30 + b"\n", b"y\x04", b"\n"):
        rc, _, ui = interact(f, ["--revision", 1, "provider-key-delete", "p"], [(b"[y/N]", answer)])
        expect("E07 invalid reply", rc != 0 and b"DELETE_" not in ui, input_size=len(answer))
    # 不同终端之间不能传递确认，终端不能读完整行或不能中断时也必须直接拒绝。
    for name, flag in (("split", 0), ("noncanonical", termios.ICANON), ("no-interrupt", termios.ISIG)):
        args = ["--revision", 1, "provider-key-delete", "p"]
        rc, obj, ui = interact(f, args, [], queued=b"y\n", split=not flag, disable=flag)
        expect("E07 " + name, rc == 1 and obj.get("status") == "error"
               and b"DELETE_" not in ui and b"[y/N]" not in ui)
    f.call("identity-add", "retired", "Archived")
    epoch = f.call("identity-current")["epoch"]
    f.call("--revision", epoch, "identity-remove", "retired")
    purge = ["--revision", epoch, "identity-purge", "retired"]
    rc, _, _ = interact(f, purge, [(b"full profile name", b"no\n")], queued=b"Archived\n")
    expect("A03 queued purge refused", rc != 0 and (f.root / "Identities/retired").is_dir())
    if rc != 0:
        rc, _, _ = interact(f, purge, [(b"full profile name", b"Archived\n")])
        expect("A03 exact purge", rc == 0 and not (f.root / "Identities/retired").exists())
    for lang, provider, profile in (("en", "Provider", "guest"), ("es", "Proveedor", "invitado"),
                                    ("zh-Hans", "服务商", "访客"), ("zh-Hant", "服務商", "訪客")):
        _, _, guest_ui = interact(f, ["identity-guest-add", "Sample"], [(b"[y/N]", b"n\n")], language=lang)
        _, _, key_ui = interact(f, ["--revision", 1, "provider-key-delete", "p"], [(b"[y/N]", b"n\n")],
                                language=lang)
        args = ["grant-revoke-batch", "local", "a", "keep-a", 0, "local", "a", "keep-b", 0]
        rc, obj, ui = interact(f, args, [(b"stop ", b"cancel\n")], language=lang)
        expect("A03/E07/B11 " + lang, provider.encode() in key_ui and profile.encode() in guest_ui
               and b"DELETE_" not in key_ui and b"ADMIN_DENIED" not in guest_ui and b"[cancel]" in ui
               and rc == 0 and obj["stopped"] and obj["remaining"] == 2 and obj["results"] == [],
               guest=guest_ui.decode().splitlines()[0], key=key_ui.decode().splitlines()[0], cancel=b"[cancel]" in ui)
    assert all(not f.view("grants.platform.attempts", id=k) for k in ("keep-a", "keep-b"))
    assert not failures, failures


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="approval-", dir=workspace / "isolated") as directory:
        with closing(Fixture(Path(directory))) as f:
            f.env.update(DUNLIN_LANGUAGE="en")
            check(f, setup(f))
    assert not Path(directory).exists()
    print("PASS removed dedicated fixture")
