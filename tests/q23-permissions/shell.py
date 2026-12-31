"""Q23 Mac 能力对照。绝不启动命令助手，只有私有宿主获得独立的测试签名。"""
from contextlib import closing
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from permissions import grants, home, repo, log, identity, trace, lib

assert sys.argv[3].isalnum()
out = home / sys.argv[3]
app = out / "Shell Check.app"
helper = app / "Contents/Helpers/Dunlin Project Command.app"
signed = app / "Contents/MacOS/check"
plain = out / "standalone"
cc = ["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-mmacosx-version-min=26.0", "-Iinclude",
      "-Ibuild/native-deps/macos26/include", "-Wall", "-Wextra", "-Werror"]


def run(args, **kw):
    log("RUN", args)
    subprocess.run(args, check=True, timeout=80, **kw)


def digest(path):
    log("SHA256", path, hashlib.sha256(path.read_bytes()).hexdigest())


def compile_probe():
    out.mkdir(mode=0o700)
    objects = []
    # 本轮并行改动在会话池前增加了字段。仅 mac1 原库需要匹配其写者的头文件。
    header = repo / "reports/q23/permissions/inputs-fix1/internal-mac1.h.txt"
    pinned = hashlib.sha256(lib.read_bytes()).hexdigest() == "848532b1a7017b235b487415bdd87e7e6ac3c08a11bf585de711fc5d38649e71"
    if pinned:
        assert hashlib.sha256(header.read_bytes()).hexdigest() == "898f21e55638ab52b38c7d744eacd1f2a9a9b412151a9fe05eacadb3ba2b222f"
        digest(header)
    for path in ["modules/native_task_service/service.c", "modules/native_command/protocol.c",
                 "desktop/permissions.c", "desktop/reader.c", "desktop/workspace.c"]:
        digest(Path(path))
        obj = out / (Path(path).name + ".o")
        layout = ["-include", header] if pinned and path.startswith("desktop/") else []
        run([*cc, *layout, "-O1", "-c", path, "-o", obj])
        objects.append(obj)
    common = [*objects, lib, "-lsqlite3", "-Wl,-rpath," + str(lib.parent)]
    run(["clang", "-dynamiclib", *common, "-o", out / "libfix.dylib"])
    run([*cc, "-Os", "-ffunction-sections", "-fdata-sections", "-Wl,-dead_strip",
         Path(__file__).with_name("shell.c"), *common, "-o", plain])


def sign_test_host(program, workflow=False):
    assert not app.exists()
    signed.parent.mkdir(parents=True)
    helper.parent.mkdir()
    (app / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
        CFBundleIdentifier="org.dunlin.desktop.acceptance", CFBundleExecutable="check", CFBundlePackageType="APPL")))
    # 仅安装本测试自产程序，既有 Xcode bundle 内所有二进制原地只读使用。
    assert program in (plain, out / "probe") and program.resolve().parent == out
    shutil.copy2(program, signed)
    run(["sh", "scripts/build-macos-project-command.sh", helper, "-",
         helper / "Contents/MacOS/dunlin-project-command-supervisor"])
    if workflow:
        # 只读取已有的固定输入，明确传入两条路径，禁止进入下载、构建或恢复分支。
        cache = repo / "build/native-deps/worker-guest"
        run(["python3", "-B", repo / "scripts/worker-guest/restore.py", "--check-cache", cache])
        run(["sh", "scripts/stage-macos-worker-guest.sh", app], env=dict(
            os.environ, DUNLIN_WORKER_GUEST_KERNEL=str(cache / "kernel"),
            DUNLIN_WORKER_GUEST_RAMDISK=str(cache / "initramfs.gz")))
        for file in [app / "Contents/Helpers/dunlin-worker-guest-helper",
                     *sorted((app / "Contents/Resources").glob("worker-guest*"))]:
            digest(file)
    run(["/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", app])
    run(["/usr/bin/codesign", "--verify", "--strict", "--deep", app])
    run(["/usr/bin/codesign", "-d", "--entitlements", "-", "--xml", helper])
    for path in [signed, *sorted((helper / "Contents/MacOS").iterdir())]:
        digest(path)


class Host(grants.Fixture):
    target = plain

    def command(self, args, identity):
        assert identity == "local"
        return [self.target, self.root, *map(str, args)]

    def verify(self, available, saved, service=False):
        run([self.target, self.root, "verify", str(int(available)), str(int(saved)), str(int(service))],
            env=self.env, cwd=self.base, stdin=subprocess.DEVNULL)


def exercise(f):
    off = dict(identity="local", chat="a", enabled=False, supported=True)
    on = dict(off, enabled=True)
    missing = dict(off, supported=False)
    with f.writer() as (_, s):
        grants.chats(s)
    f.verify(False, False, True)
    assert f.call("shell-status", "a") == missing
    f.call("shell-set", "a", "on", code=1, body=b"enable\n")
    f.call("shell-clear", "a", code=1)
    f.target = signed
    f.verify(True, False, True)
    assert f.call("shell-status", "a") == off
    f.call("shell-set", "a", "on", code=64, body=b"enable\n")
    f.call("shell-status", "missing", code=1)
    f.review("shell-set", "a", "on", word="yes", code=1)
    assert f.call("shell-status", "a") == off
    with f.writer():
        f.review("shell-set", "a", "on", word="enable", code=69)
    with f.sql() as db:
        log("CHATS", db.execute("SELECT id,state FROM chats ORDER BY id").fetchall())
    run([f.target, f.root, "offline", "a"], env=f.env, cwd=f.base, stdin=subprocess.DEVNULL)
    assert f.review("shell-set", "a", "on", word="enable") == on
    f.verify(True, True)
    assert f.call("shell-status", "a") == on
    assert f.call("shell-status", "b") == dict(off, chat="b")
    f.target = plain
    f.verify(False, True)
    assert f.call("shell-status", "a") == missing
    f.call("shell-clear", "a", code=1)
    f.target = signed
    assert f.call("shell-status", "a") == on
    with f.sql() as db:
        assert db.execute("SELECT chat,enabled FROM chat_shell_preferences").fetchall() == [("a", 1)]
        db.execute("UPDATE chats SET state=? WHERE id='a'", ('{"active":true}',))
    f.review("shell-clear", "a", word="disable", code=1)
    assert f.call("shell-status", "a") == on
    with f.sql() as db:
        db.execute("UPDATE chats SET state=NULL WHERE id='a'")
    f.review("shell-clear", "a", word="cancel", code=1)
    assert f.call("shell-status", "a") == on
    assert f.review("shell-clear", "a", word="disable") == off
    assert f.review("shell-set", "a", "off", word="disable") == off
    f.verify(True, False)
    with f.sql() as db:
        assert db.execute("SELECT chat,enabled FROM chat_shell_preferences").fetchall() == [("a", 0)]
        assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
    log("PASS B09", "signed helper, standalone, identical read/write projection, stored bit preserved",
        "TTY, cancel, concurrent writer, busy turn blocked, no approval record, no command execution")


if __name__ == "__main__":
    before = identity()
    log("INPUT", sys.argv, before)
    if sys.argv[4] == "compile":
        compile_probe()
    elif sys.argv[4] in ("sign-ui", "sign-workflow"):
        # 给离屏应用与普通程序提供同源的正反样本，独立于 Xcode 原包。
        sign_test_host(out / "probe", sys.argv[4] == "sign-workflow")
        assert grants.shell_host(signed) and not grants.shell_host(out / "probe")
    else:
        assert sys.argv[4] in ("sign", "verify")
        if sys.argv[4] == "sign":
            sign_test_host(plain)
        for p in [plain, signed, Path(__file__), Path(__file__).with_name("shell.c")]:
            digest(p)
        with tempfile.TemporaryDirectory(prefix="sh") as base, trace(), closing(Host(Path(base).resolve())) as host:
            exercise(host)
    assert before == identity()
