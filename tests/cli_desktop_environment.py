"""仅核对签名助手状态。使用仓库真实的沙箱助手，不启动命令、模型或 GUI。"""
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from cli_desktop_controls import I, P, S, cli, data, encode, sdk, take
from desktop_fixture_sqlite import connect

sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
COMMAND = "command-environment-status"
OP = "command.environment.status"
HELPER = "Dunlin Project Command.app"
SUPERVISOR = "dunlin-project-command-supervisor"
CODESIGN = "/usr/bin/codesign"
ENTITLEMENTS = ROOT / "dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements"


def checked(*args):
    result = subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
    assert result.returncode == 0, (args[0], result.returncode, result.stderr[-640:])
    return result.stdout


def sign(target, *options):
    # 只签名临时副本，使用本地临时签名，不访问开发者凭据，也不要求时间戳服务。
    checked(CODESIGN, "--force", "--sign", "-", "--timestamp=none", *options, target)


def build_helper(base):
    helper = base / HELPER
    binaries = helper / "Contents/MacOS"
    checked("/bin/sh", ROOT / "scripts/build-macos-project-command.sh", helper, "-", binaries / SUPERVISOR)
    checked(CODESIGN, "--verify", "--strict", "--deep", helper)
    rights = plistlib.loads(checked(CODESIGN, "-d", "--entitlements", "-", "--xml", helper))
    assert rights["com.apple.security.app-sandbox"] is True
    for name in ("dunlin-project-command", SUPERVISOR):
        print("signed test helper", name, hashlib.sha256((binaries / name).read_bytes()).hexdigest())
    return helper


def host(base, name, helper=None, identifier="org.dunlin.desktop.acceptance", wrong_id=False):
    # 与原生验收宿主一样，使用独立签名包让实际 CLI 成为主进程。
    app = base / (name + ".app")
    contents = app / "Contents"
    binary = contents / "MacOS/Probe"
    binary.parent.mkdir(parents=True)
    # 正式包的外层命令只校验自身路径并转交签名子应用。临时宿主复制实现，原入口仍按原路径实测。
    candidate = Path(cli)
    if candidate.parent.name == "MacOS" and candidate.parent.parent.name == "Contents":
        nested_cli = candidate.parents[1] / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
        if nested_cli.is_file():
            candidate = nested_cli
    shutil.copyfile(candidate, binary)
    binary.chmod(0o700)
    info = dict(CFBundleIdentifier=identifier, CFBundleName=name, CFBundlePackageType="APPL",
                CFBundleExecutable="Probe", CFBundleVersion="1")
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    if helper:
        nested = contents / "Helpers" / HELPER
        shutil.copytree(helper, nested)
        if wrong_id:
            # 外层和内层签名仍全部有效，只有监督进程的签名标识不受宿主认可。
            sign(nested / "Contents/MacOS" / SUPERVISOR, "--options", "runtime",
                 "--identifier", "org.dunlin.fixture.other-supervisor")
            sign(nested, "--options", "runtime", "--entitlements", ENTITLEMENTS)
    sign(app)
    checked(CODESIGN, "--verify", "--strict", "--deep", app)
    return binary


def invoke(binary, root, *args, identity="local", code=0):
    flags = ["--identity", identity] if identity is not None else []
    p = subprocess.run([binary, "--desktop-data", root, "--json", *flags, *args],
                       cwd=root.parent, input=b"private-stdin\n", capture_output=True, timeout=20)
    assert p.returncode == code, (args, p.returncode, p.stdout[:160], p.stderr[:160])
    for marker in (bytes(root.parent), b"private-", b"SecStaticCode", b"org.dunlin.", HELPER.encode()):
        assert marker not in p.stdout + p.stderr, (marker, args)
    if not p.stdout:
        assert code == 64 and p.stderr.startswith(b"Dunlin Command"), args
        return None
    assert p.stdout.count(b"\n") == 1 and p.stdout.endswith(b"\n"), args
    answer = json.loads(p.stdout)
    if code:
        assert set(answer) == {"status", "text"} and answer["status"] == "error"
    return answer


def expected(reason=None, identity="local"):
    return dict(identity=identity, backend="unavailable" if reason else "local",
                local=dict(available=not reason, reason=reason))


def cases(base):
    root = base / "domain"
    root.mkdir(mode=0o700)
    assert COMMAND.encode() in checked(cli, "--help")
    helper = build_helper(base)
    full = host(base, "Complete", helper)
    missing = host(base, "Missing")
    unsupported = host(base, "Standalone", helper, identifier="org.dunlin.command")
    wrong = host(base, "Wrong", helper, wrong_id=True)
    # 即便同处一目录、存在工作区设置路径，独立进程也不能据此推断助手可用。
    (root / "command-environment-path").write_text(str(helper))
    catalog = sdk.dc_identity_open(bytes(root))
    store = sdk.dc_open(bytes(root))
    assert catalog and store
    try:
        invoke(full, root, COMMAND, code=69)
        assert sdk.dc_bind_identity(store, b"local")
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other",
                    name="第二个合成身份", kind="person", members=[]))))
        direct = data(sdk.dc_workspace_request(store, encode({"op": OP})))
        assert dict(direct, identity="local") == expected("unsupported_host")
        assert not take(sdk.dc_workspace_request(store, encode(dict(op=OP, extra=True))))["ok"]
        with closing(connect(root / "conversations.sqlite")) as db:
            version = db.execute("PRAGMA data_version").fetchone()
            before = set(root.iterdir())
            raw = invoke(cli, root, COMMAND)
            assert raw in (expected(), expected("unsupported_host"), expected("helper_unavailable"),
                           expected("signature_invalid")), raw
            if not any(parent.suffix == ".app" for parent in Path(cli).parents):
                assert raw == expected("unsupported_host")
            if (Path(cli).parents[1] / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin").is_file():
                assert raw == expected(), raw
            print("input CLI status", json.dumps(raw, sort_keys=True))
            for label, binary, reason in (
                ("unsupported host", unsupported, "unsupported_host"),
                ("missing helper", missing, "helper_unavailable"),
                ("wrong supervisor ID", wrong, "helper_unavailable"),
                ("complete host", full, None),
            ):
                status = invoke(binary, root, COMMAND)
                assert status == expected(reason), (label, status)
                print(label, json.dumps(status, sort_keys=True))
            print("PASS SDK schema, unsupported command host, missing helper, valid signature with wrong supervisor ID, full host")
            invoke(full, root, COMMAND, identity=None, code=64)
            invoke(full, root, COMMAND, identity="other", code=69)
            for args in (("--revision", "0", COMMAND), ("--stdin", COMMAND), (COMMAND, "private-argument"),
                         ("--permissions", "agent", COMMAND), ("--terminal-approval", COMMAND),
                         ("--chat-permissions", COMMAND), ("--config", "private-config", COMMAND)):
                invoke(full, root, *args, code=64)
            lock = root / "guest.locked"
            lock.touch(mode=0o600)
            try:
                invoke(full, root, COMMAND, code=69)
            finally:
                lock.unlink()
            assert version == db.execute("PRAGMA data_version").fetchone()
            assert before == set(root.iterdir())
            assert not db.execute("SELECT 1 FROM sqlite_master WHERE name='remote_hosts'").fetchone()
            print("PASS no data commit or registration initialization with writer held, guest lock and mixed options rejected")
        epoch = next(r["epoch"] for r in rows if r["selected"])
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=epoch))))
        other = next(r for r in rows if r["selected"])
        assert other["id"] == "other"
        second = sdk.dc_open(os.fsencode(other["directory"]))
        assert second
        try:
            assert sdk.dc_bind_identity(second, b"other")
            invoke(full, root, COMMAND, code=69)
            assert invoke(full, root, COMMAND, identity="other") == expected(identity="other")
            # 将身份的子目录误作根目录时，默认主体不能借用这个已归属他人的数据库。
            wrong_root = Path(other["directory"])
            nested = sdk.dc_identity_open(bytes(wrong_root))
            assert nested
            try:
                invoke(full, wrong_root, COMMAND, identity="local", code=69)
            finally:
                sdk.dc_identity_close(nested)
        finally:
            sdk.dc_close(second)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    assert invoke(full, root, COMMAND, identity="other") == expected(identity="other")
    # 只移走临时副本的监督进程。再次检查同一宿主，旧的成功结果必须失效。
    supervisor = full.parents[1] / "Helpers" / HELPER / "Contents/MacOS" / SUPERVISOR
    supervisor.rename(base / "removed-supervisor")
    unavailable = invoke(full, root, COMMAND, identity="other")
    assert unavailable == expected("helper_unavailable", "other")
    print("removed supervisor", json.dumps(unavailable, sort_keys=True))
    print("PASS selected identity switch, offline read, previously verified helper no longer available")


def main():
    assert sys.platform == "darwin" and len(sys.argv) == 3
    with tempfile.TemporaryDirectory(prefix="dunlin-command-environment-") as folder:
        base = Path(folder).resolve()
        for name in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
                     "XDG_CACHE_HOME", "TMPDIR", "CLANG_MODULE_CACHE_PATH"):
            os.environ[name] = str(base)
        cases(base)


if __name__ == "__main__":
    main()
