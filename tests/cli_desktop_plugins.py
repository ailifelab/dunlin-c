"""用隔离身份、真实桌面服务和无外部效果的自有包验证插件命令。参数为 CLI SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time

# 隔离解释器模式下也只从本仓库加载测试夹具。
sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import cli, data, sdk, take
from desktop_catalog_bundle_fixture import create_archive, encode, sha, signed, signer
from desktop_fixture_sqlite import isolated_sqlite

repo = Path(__file__).resolve().parents[1]
python = Path(os.environ.get("DUNLIN_TEST_PLUGIN_PYTHON", sys.executable)).resolve()
python_assets = Path(os.environ.get("DUNLIN_TEST_PLUGIN_ASSETS", repo)).resolve()
python_host = ("python", str(python_assets), str(python))
sdk.dc_extensions_call.argtypes = [C.c_void_p, C.c_char_p, C.c_void_p]
sdk.dc_extensions_call.restype = C.c_void_p
private = [b"PRIVATE_", b"password", b"apiKey", b"credentialID", b"unknown-ability", b"127.0.0.1",
           b"example.invalid", b"worker.py", b"hosts/python", b"private-config"]
bad_hash = "0" * 64


@contextmanager
def owner(root):
    cat = sdk.dc_identity_open(os.fsencode(root))
    assert cat
    db = sdk.dc_open(os.fsencode(root))
    try:
        assert db
        yield db
    finally:
        sdk.dc_close(db)
        sdk.dc_identity_close(cat)


def extension(db, op, **fields):
    return take(sdk.dc_extensions_call(db, encode(dict(op=op, **fields)), None))


def call(db, op, **fields):
    reply = extension(db, op, **fields)
    assert reply["ok"], (op, reply.get("error"))
    return reply.get("data")


def read_sdk(root, op, **fields):
    return take(sdk.dc_read_view(os.fsencode(root), encode(dict(op=op, **fields))))


def command(root, identity, args):
    return [cli, "--desktop-data", str(root), "--json"] + (
        ["--identity", identity] if identity else []) + list(map(str, args))


def check(args, actual, code, out, err):
    for marker in private:
        assert marker not in out + err, (args[0], "private value in response")
    assert actual == code, (args[0], actual, code, out[:360], err[-250:])
    assert len(out.splitlines()) == 1, (args[0], out[:200])
    row = json.loads(out)
    if code:
        assert row["status"] == "error" and isinstance(row["text"], str), row
    else:
        assert row["identity"] in ("local", "other"), row
    return row


def run(root, *args, code=0, identity="local", body=b"", answers=None, before_confirm=None):
    cmd = command(root, identity, args)
    if answers is None:
        p = subprocess.run(cmd, cwd=root.parent, input=body, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=45)
        assert not p.stderr, (args[0], p.stderr[:160])
        return check(args, p.returncode, code, p.stdout, p.stderr)
    # 只为本测试的明确管理操作应答。没有模型、任务或工具审批通道。
    assert not body
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(cmd, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as p:
            seen = b""
            try:
                for i, answer in enumerate(answers, 1):
                    until = time.monotonic() + 50
                    while seen.count(b"[y/N]") < i:
                        if p.poll() is not None:
                            raise AssertionError((args[0], p.returncode, p.stdout.read(320), seen[-250:]))
                        assert time.monotonic() < until, (args[0], seen[-250:])
                        if select.select([master], [], [], 0.25)[0]:
                            seen += os.read(master, 8192)
                    name = next(arg for arg in args if str(arg).startswith("plugin-"))
                    assert ("Identity " + identity + ", " + name).encode() in seen
                    if i == 2:
                        assert b"Review {" in seen and b'"assetSha256"' in seen and b'"review"' in seen
                    if before_confirm:
                        before_confirm(seen)
                    os.write(master, answer.encode() + b"\n")
                out, _ = p.communicate(timeout=50)
                while select.select([master], [], [], 0)[0]:
                    seen += os.read(master, 8192)
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
            assert seen.count(b"[y/N]") == len(answers)
            return check(args, p.returncode, code, out, seen)
    finally:
        os.close(master)
        os.close(slave)


def confirm(root, *args, **kw):
    return run(root, *args, answers=["yes"], **kw)


def manifest(name, host="native-theme", version="1.0.0"):
    obj = dict(protocol="dunlin.extension", major=1, packageId=name, version=version, kind="plugin",
               displayName="PRIVATE_LABEL", engines=dict(dunlin="desktop@1", host=host),
               platforms=["macos", "linux"], architectures=["arm64", "x86_64"],
               capabilities=[], requires=[], dependencies=[])
    if host == "native-theme":
        obj.update(kind="theme", theme=dict(scheme="dark", tokens=dict(accent="#7755ff")))
    elif host == "python":
        obj.update(entry="main.py", capabilities=["trusted-full-host", "resources.read", "unknown-ability"])
    elif host == "node-dsh":
        obj["engines"]["dsh"] = "0.2.1-rc.3"
        obj.update(entry="index.ts", capabilities=["trusted-full-host"], requires=["dunlin.contributions@1"])
    return obj


def package(base, name, host="native-theme", version="1.0.0", bad=False):
    path = base / name
    path.mkdir(mode=0o700, exist_ok=True)
    (path/"dunlin.json").write_bytes(encode(manifest(name, host, version)))
    if host == "python":
        line = ("raise ValueError('PRIVATE_DIAGNOSTIC')" if bad else
                "api.register_command('probe', lambda _: {'seen': config.get('tag', '')})")
        (path/"main.py").write_text("def activate(api, config):\n    " + line + "\n")
    elif host == "node-dsh":
        (path/"index.ts").write_text("export const name='owned'; export const inject=['dunlin'];"
                                     "export function apply(ctx){ctx.dunlin.registerCommand(ctx,'observe',"
                                     "args=>({text:'owned'}));}")
    return path


def reference(row):
    return row["source"], row["package"], row["version"]


def info(row, version=None):
    return next(v for v in row["versions"] if v["version"] == (version or row["version"]))


def bound(row, version=None):
    v = info(row, version)
    return row["source"], row["package"], v["version"], v["digest"]


def save(root, ref, old, body, code=0, digest=None):
    return run(root, "--stdin", "plugin-config-save", *ref, old, digest or sha(body), "confirm-replace",
               body=body, code=code)


def controls(root):
    help_text = subprocess.check_output([cli, "help"], cwd=root.parent)
    for name in ("plugin-list", "plugin-install", "plugin-compat-switch", "plugin-source-verify", "plugin-grants"):
        assert name.encode() in help_text
    for args in [("plugin-unknown",), ("plugin-list", "extra"), ("--revision", "1", "plugin-list"),
                 ("--stdin", "plugin-list"), ("--config", "x", "plugin-list"),
                 ("--permissions", "agent", "plugin-list"), ("--approval-default", "yes", "plugin-list"),
                 ("plugin-import", "relative"), ("plugin-config", "s", "p"), ("plugin-grants", "s", "p", "both"),
                 ("plugin-enable", "s", "p", "1", bad_hash, "shell", "/tmp", "/bin/sh"),
                 ("plugin-policy-set", "true", "true"), ("--revision", "1", "plugin-policy-set", "yes", "true"),
                 ("plugin-faults", "0"), ("plugin-faults", "9223372036854775808"),
                 ("plugin-compat-switch", "/tmp", "/bin/node", "rollback", "-1"),
                 ("plugin-python-enable", "/tmp", "/bin/sh"), ("plugin-source-add", "id", "test",
                                                               "https://name:password@example.invalid", bad_hash)]:
        run(root, *args, code=64)
    run(root, "plugin-list", identity=None, code=64)
    run(root, "plugin-list", identity="other", code=69)
    assert run(root, "plugin-list") == {"identity": "local", "plugins": []}
    assert run(root, "plugin-compat-history")["transitions"] == []
    assert run(root, "plugin-compat-status") == dict(identity="local", enabled=False, state="off",
                                                    nodeConfigured=False, generation=0)
    assert run(root, "plugin-faults")["faults"] == []
    policy = run(root, "plugin-policy")
    assert policy == dict(identity="local", revision=1, isolateNetworkFailure=False, isolateRateLimit=False)
    write = ("--revision", "1", "plugin-policy-set", "true", "true")
    run(root, *write, code=64, body=b"yes\n")
    run(root, *write, code=1, answers=["n"])
    assert run(root, "plugin-policy") == policy
    assert confirm(root, *write) == dict(identity="local", revision=2, isolateNetworkFailure=True,
                                         isolateRateLimit=True)
    confirm(root, *write, code=1)
    with owner(root):
        confirm(root, "--revision", "2", "plugin-policy-set", "true", "true", code=69)
        assert run(root, "plugin-grants", "s", "p", "active")["grants"] == []
        assert run(root, "plugin-list")["plugins"] == []
        assert run(root, "plugin-policy")["revision"] == 2
        assert run(root, "plugin-compat-status")["state"] == "off"
        assert run(root, "plugin-compat-history")["transitions"] == []
        assert run(root, "plugin-faults")["faults"] == []
        assert run(root, "plugin-switches", "s", "p")["switches"] == []
        print("PASS read-only views while the identity and desktop writer are held")
    print("PASS help, strict arguments, identity, stdin, terminal decline, policy revision and competing writer")


def local(root):
    path = package(root.parent, "owned-theme")
    imported, = run(root, "plugin-import", path)["plugins"]
    ref = reference(imported)
    assert ref == ("local:" + sha(os.fsencode(path.resolve())), path.name, "1.0.0")
    assert not imported["enabled"] and info(imported)["permissionModel"] == "theme"
    assert run(root, "plugin-permissions", *ref)["plugin"] == imported
    assert run(root, "plugin-switches", *ref[:2])["switches"] == []
    run(root, "plugin-import", root, code=1)
    run(root, "plugin-import", root.parent, code=1)
    invalid = package(root.parent, "symlink")
    (invalid/"bad").symlink_to(path/"dunlin.json")
    run(root, "plugin-import", invalid, code=1)
    native = package(root.parent, "unregistered", "native-library")
    # 无可执行内容。未知宿主不能借目录导入绕过正式适配器。
    (native/"dunlin.json").write_bytes(encode(dict(manifest(native.name, "native-library"), entry="dummy.dylib")))
    (native/"dummy.dylib").write_bytes(b"not executable")
    run(root, "plugin-import", native, code=1)
    (path/"dunlin.json").write_bytes(encode(dict(manifest(path.name), displayName="other")))
    run(root, "plugin-import", path, code=1)
    assert run(root, "plugin-list")["plugins"] == [imported]
    package(root.parent, path.name, version="2.0.0")
    newer, = run(root, "plugin-import", path)["plugins"]
    assert newer["version"] == "1.0.0" and len(newer["versions"]) == 2
    exact = bound(newer, "2.0.0")
    run(root, "plugin-enable", *exact, code=64, body=b"yes\n")
    run(root, "plugin-enable", *exact, code=1, answers=["no"])
    confirm(root, "plugin-select", *exact[:3], bad_hash, code=1)
    assert run(root, "plugin-list")["plugins"] == [newer]
    selected = confirm(root, "plugin-select", *exact)["plugin"]
    assert selected["version"] == "2.0.0" and not selected["enabled"]
    assert confirm(root, "plugin-enable", *exact)["activationVerified"]
    confirm(root, "plugin-select", *bound(imported), code=1)
    confirm(root, "plugin-enable", *bound(imported), code=1)
    confirm(root, "plugin-update", *bound(imported), bad_hash, code=1)
    assert confirm(root, "plugin-update", *bound(imported), exact[3])["plugin"]["version"] == "1.0.0"
    confirm(root, "plugin-update", *bound(imported), exact[3], code=1)
    assert confirm(root, "plugin-update", *exact, info(imported)["digest"])["activationVerified"]
    confirm(root, "plugin-disable", *ref, code=1)
    assert run(root, "plugin-list")["plugins"][0]["enabled"]
    assert not confirm(root, "plugin-disable", *exact[:3])["plugin"]["enabled"]
    confirm(root, "plugin-update", *bound(imported), exact[3], code=1)
    assert not confirm(root, "plugin-recover", *exact)["plugin"]["enabled"]
    confirm(root, "plugin-rollback", *exact, "0"*32, code=1)
    run(root, "plugin-remove", *ref[:2], code=64, body=b"yes\n")
    run(root, "plugin-remove", *ref[:2], code=1, answers=["no"])
    assert len(run(root, "plugin-list")["plugins"][0]["versions"]) == 2
    assert confirm(root, "plugin-remove", *ref[:2])["removed"]
    run(root, "plugin-remove", *ref[:2], answers=[], code=1)
    assert run(root, "plugin-list")["plugins"] == [] and (path/"dunlin.json").is_file()
    print("PASS native theme, immutable versions, stale selection, symlinks, version change, decline, exact removal")


def python_plugins(root):
    assert confirm(root, "plugin-python-enable", *python_host[1:])["configured"]
    fake = root.parent/"fake"
    (fake/"hosts/python").mkdir(parents=True)
    (fake/"hosts/python/worker.py").write_text("# 非发行脚本\n")
    confirm(root, "plugin-python-enable", fake, python, code=1)
    for name in ("worker.py", "sandbox_linux.py", "runtime_identity.py", "recovery_trial.py"):
        (fake/"hosts/python"/name).write_bytes((repo/"hosts/python"/name).read_bytes())
    (fake/"hosts/python/unlisted.py").write_text("# 本测试的无副作用文件\n")
    confirm(root, "plugin-python-enable", fake, python, code=1)
    minimal = root.parent/"minimal"
    (minimal/"hosts/python").mkdir(parents=True)
    for name in ("worker.py", "sandbox_linux.py"):
        (minimal/"hosts/python"/name).write_bytes((repo/"hosts/python"/name).read_bytes())
    assert confirm(root, "plugin-python-enable", minimal, python)["configured"]
    (minimal/"hosts/python/recovery_trial.py").symlink_to(repo/"hosts/python/recovery_trial.py")
    confirm(root, "plugin-python-enable", minimal, python, code=1)
    print("PASS approved Python bootstrap, extra module, altered worker and adjacent link rejected")
    path = package(root.parent, "owned-python", "python")
    run(root, "plugin-import", path, code=1)
    row, = confirm(root, "plugin-import", path, *python_host)["plugins"]
    ref = reference(row)
    fields = dict(zip(("source", "package", "version"), ref))
    exact = bound(row)
    v = info(row)
    assert not row["enabled"] and v["permissionModel"] == "trusted-full-host"
    assert v["capabilities"] == ["trusted-full-host", "resources.read"] and v["otherCapabilities"] == 1
    old = run(root, "plugin-config", *ref)["hash"]
    assert old == sha(b"{}")
    body = b'{"tag":"private-config","options":{"items":[1,true,null]}}\n'
    for invalid in [b"", b"{}", b"[]", b"nul\x00", b"\xff", b'{"a":3,"a":7}', b'{"a":"\\u0000"}',
                    b'{"apiKey":"PRIVATE_SETTING","password":"PRIVATE_NESTED"}',
                    b'{"values":[{"ACCESS_TOKEN":"PRIVATE_SETTING"}]}', b'{"headers":{"Authorization":"x"}}',
                    b'{"op":"extensions.restore"}', b'{"values":[{"sql":"PRIVATE_SETTING"}]}',
                    b"{" + b" "*32767 + b"}"]:
        save(root, ref, old, invalid, code=64, digest=bad_hash if invalid == b"{}" else None)
    run(root, "--stdin", "plugin-config-save", *ref, old, sha(body), "yes", body=body, code=64)
    run(root, "--stdin", "plugin-config-save", *ref, old, sha(body), "confirm-replace",
        identity="other", body=body, code=69)
    with owner(root) as db:
        save(root, ref, old, body, code=69)
        assert call(db, "extensions.config.get", **fields)["config"] == {}
        assert run(root, "plugin-config", *ref)["hash"] == old
        assert info(run(root, "plugin-permissions", *ref)["plugin"])["digest"] == exact[3]
        # 已存在的图形端私有设置也不得通过新只读接口或 CLI 回传。
        stored = {"apiKey": "PRIVATE_SETTING", "password": "PRIVATE_NESTED"}
        seeded = call(db, "extensions.config.save", config=stored, expectedHash=old, **fields)
        assert seeded["config"] == stored and seeded["hash"] != old
        old = seeded["hash"]
        assert run(root, "plugin-config", *ref)["hash"] == old
        if hasattr(sdk, "dc_extensions_read"):
            filtered = read_sdk(root, "extensions.config.get", **fields)
            assert filtered["data"]["hash"] == old and all(marker not in encode(filtered) for marker in private)
    exact_limit = b'{"x":"' + b"a"*(32768-8) + b'"}'
    assert len(exact_limit) == 32768
    mid = save(root, ref, old, exact_limit)["hash"]
    assert mid == sha(exact_limit)
    saved = save(root, ref, mid, body)["hash"]
    assert saved == sha(body[:-1])
    save(root, ref, mid, b"{}", code=1)
    assert run(root, "plugin-config", *ref)["hash"] == saved
    confirm(root, "plugin-enable", *exact, code=1)
    confirm(root, "plugin-enable", *exact[:3], bad_hash, *python_host, code=1)
    run(root, "plugin-enable", *exact, *python_host, code=1, answers=["n"])
    assert not run(root, "plugin-list")["plugins"][0]["enabled"]
    active = confirm(root, "plugin-enable", *exact, *python_host)
    assert active["activationVerified"] and active["plugin"]["enabled"]
    save(root, ref, saved, b"{}", code=1)
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        assert db.execute("SELECT enabled,runtime_instance FROM extension_bindings").fetchall() == [(1, "")]
        assert db.execute("SELECT status FROM extension_calls").fetchall() == [("reported",)]*2
    with owner(root) as db:
        call(db, "extensions.assets", path=str(python_assets))
        assert call(db, "extensions.restore")["restored"] == 1
        assert call(db, "extensions.config.get", **fields)["config"] == json.loads(body)
        if hasattr(sdk, "dc_extensions_read"):
            view = read_sdk(root, "extensions.config.get", **fields)
            assert view["ok"] and view["data"]["hash"] == saved and "config" not in view["data"]
            assert all(marker not in encode(view) for marker in private)
            for op in ("extensions.config.save", "extensions.restore", "extensions.command",
                       "extensions.bind", "extensions.uninstall", "compat.switch"):
                refused = read_sdk(root, op, **fields)
                assert not refused["ok"] and refused["error"] == "unsupported_read_view"
            assert call(db, "extensions.config.get", **fields)["active"]
            print("PASS SDK hash-only configuration while the worker is live, six mutating requests refused")
        else:
            print("UNVERIFIED older observer SDK does not export dc_extensions_read")
        # 仅在测试域内调用自有无副作用的固定探针。产品 CLI 不提供自由派发入口。
        probe = call(db, "extensions.command", command="probe", arguments={}, **fields)
        assert probe["data"] == {"seen": "private-config"}
        assert call(db, "extensions.quiesce")["closed"] == 1
    assert not confirm(root, "plugin-disable", *ref)["plugin"]["enabled"]
    assert confirm(root, "plugin-enable", *exact, *python_host)["activationVerified"]
    assert run(root, "plugin-config", *ref)["hash"] == saved
    assert not confirm(root, "plugin-disable", *ref)["plugin"]["enabled"]
    print("PASS Python worker, saved config at 32768 bytes, malformed and stale input, explicit trust, activation, "
          "audited shutdown, SDK restart and private-configuration probe")

    package(root.parent, path.name, "python", "2.0.0", bad=True)
    updated, = confirm(root, "plugin-import", path, *python_host)["plugins"]
    assert updated["version"] == ref[2] and not updated["enabled"]
    failed = bound(updated, "2.0.0")
    with owner(root) as db:
        call(db, "extensions.assets", path=str(python_assets))
        call(db, "python.configure", executable=str(python))
        call(db, "extensions.bind", enabled=True, acceptHostPermissions=True, **fields)
        result = extension(db, "extensions.bind", source=ref[0], package=ref[1], version=failed[2],
                           enabled=True, acceptHostPermissions=True)
        assert not result["ok"] and result["error"] == "extension_activation_failed"
        assert call(db, "extensions.switches", source=ref[0], package=ref[1])[0]["rollbackAvailable"]
    switches, = run(root, "plugin-switches", *ref[:2])["switches"]
    assert switches["outcome"] == "failed" and switches["previousDigest"] == exact[3]
    assert switches["targetDigest"] == failed[3] and switches["targetActivate"] == "reported_failure"
    faults = run(root, "plugin-faults")["faults"]
    assert faults[0]["error"] == "extension_activation_failed" and faults[0]["isolationResult"] == "quarantined"
    if hasattr(sdk, "dc_extensions_read"):
        with owner(root) as db:
            details = call(db, "extensions.faults")[0]
            fault = read_sdk(root, "extensions.faults")["data"][0]
            assert fault["id"] == details["id"] == faults[0]["id"]
            assert "diagnostic" in details and "diagnostic" not in fault and b"PRIVATE_" not in encode(fault)
            print("PASS SDK reader excludes diagnostic body while preserving fault identity")
    assert not run(root, "plugin-faults", faults[0]["id"])["faults"]
    assert info(run(root, "plugin-list")["plugins"][0], "2.0.0")["quarantined"]
    confirm(root, "plugin-enable", *failed, *python_host, code=1)
    if sys.platform == "darwin":
        confirm(root, "plugin-recover", *failed, *python_host, code=1)
        assert info(run(root, "plugin-list")["plugins"][0], "2.0.0")["quarantined"]
    undo = ("plugin-rollback", *exact, switches["id"], *python_host)
    run(root, *undo, answers=["n"], code=1)
    confirm(root, "plugin-rollback", *exact, "0"*32, *python_host, code=1)
    assert confirm(root, *undo)["activationVerified"]
    confirm(root, *undo, code=1)
    assert run(root, "plugin-switches", *ref[:2])["switches"][0]["rollback"] == "reported"
    assert confirm(root, "plugin-remove", *ref[:2])["removed"]
    assert run(root, "plugin-faults")["faults"] == faults
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        for table in ("extension_versions", "extension_bindings", "extension_configuration"):
            assert db.execute("SELECT count(*) FROM " + table).fetchone() == (0,)
    assert not confirm(root, "plugin-python-disable")["configured"]
    print("PASS failed switch, quarantine, redacted fault, rollback once, uninstall with retained fault history")


def signed_source(root, name, url):
    source, = confirm(root, "plugin-source-add", name, "PRIVATE_TITLE", url, signer.public)["sources"]
    assert source["id"] == name and source["revision"] == -1 and source["enabled"]


def verify(root, name, envelope, code=0):
    raw = envelope.encode()
    return run(root, "--stdin", "plugin-source-verify", name, sha(raw), "confirm-verify", body=raw, code=code)


def markets(root):
    url = "https://example.invalid"
    signed_source(root, "owned", url+"/catalog")
    confirm(root, "plugin-source-rename", "owned", "PRIVATE_NEW")
    theme = manifest("signed-theme")
    entry, archive = create_archive(url, theme, {"dunlin.json": encode(theme)})
    envelope = signed(1, [entry])
    invalid = dict(json.loads(envelope), signature="00"*64)
    verify(root, "owned", json.dumps(invalid), code=1)
    assert run(root, "plugin-catalog")["sources"][0]["revision"] == -1
    source, = verify(root, "owned", envelope)["sources"]
    assert source["revision"] == 1
    v = source["entries"][0]["versions"][0]
    assert v["digest"] == sha(archive) and v["installable"] and not v["installed"]
    assert run(root, "plugin-catalog")["sources"] == [source]
    ref = ("owned", theme["packageId"], theme["version"])
    plan = run(root, "plugin-plan", *ref)
    assert plan["source"] == "owned" and plan["version"] == theme["version"]
    assert plan["items"] == [dict(package=ref[1], version=ref[2], kind="theme",
                                  digest=sha(archive), manifestDigest=sha(encode(theme)))]
    confirm(root, "plugin-install", *ref, bad_hash, code=1)
    confirm(root, "plugin-assets-install", *ref, sha(archive), code=1)
    confirm(root, "plugin-source-remove", "owned")
    verify(root, "owned", envelope, code=1)
    run(root, "plugin-plan", *ref, code=1)
    confirm(root, "plugin-source-restore", "owned")
    run(root, "--stdin", "plugin-install-file", *ref, sha(b"{}"), "confirm-install", body=b"{}", code=1)
    assert run(root, "plugin-list")["plugins"] == []
    result = run(root, "--stdin", "plugin-install-file", *ref, sha(archive), "confirm-install", body=archive)
    installed = result["plugin"]
    assert installed["source"] == "catalog:owned" and not installed["enabled"]
    reused = confirm(root, "plugin-install", *ref, plan["planDigest"])
    assert reused["items"] == [dict(plan["items"][0], reused=True)]
    assert confirm(root, "plugin-enable", *bound(installed))["activationVerified"]
    withdraw = dict(packageId=ref[1], version=ref[2], reason="PRIVATE_WITHDRAWAL")
    verify(root, "owned", signed(2, [entry], [withdraw]))
    verify(root, "owned", envelope, code=1)
    confirm(root, "plugin-enable", *bound(installed), code=1)
    confirm(root, "plugin-install", *ref, plan["planDigest"], code=1)
    confirm(root, "plugin-recover", *bound(installed), code=1)
    row, = run(root, "plugin-list")["plugins"]
    assert not row["enabled"] and info(row)["quarantined"]
    assert row["bindingEnabled"] and info(row)["reason"] == "catalog_withdrawal"
    with owner(root) as db:
        current, = call(db, "extensions.list")
        assert current["enabled"] and not current["active"] and current["versions"][0]["quarantined"]
    assert confirm(root, "plugin-remove", *reference(row)[:2])["removed"]
    print("PASS signed catalog and source lifecycle, forged signature, digest mismatch, offline archive, "
          "exact plan reuse, withdrawal and revision rollback denial")

    initial = run(root, "plugin-community-list")["sources"]
    confirm(root, "plugin-community-add", "ours", "PRIVATE_INDEX", url+"/index")
    # 对照项目提供的常用清单。这里只导入元数据，不下载任何第三方插件。
    official = (repo/"catalogs/dsh-plugins.json").read_bytes()
    known = ["dshmarket", "dsh-better-sidebar", "dsh-image-gen", "dsh-checkpoint-rewind", "dsh-catppuccin",
             "dsh-project-manager", "dsh-pet", "dsh-pet-sayaka", "dsh-pet-dafeiyu", "dsh-pet-live2d"]
    examples = run(root, "--stdin", "plugin-community-import", "ours", sha(official), "confirm-index", body=official)
    assert examples["sources"][0]["entries"] == known
    print("PASS project community index", known)
    index = encode(dict(format=1, plugins=[dict(name="owned-example", title="PRIVATE_NAME",
                   description="PRIVATE_DETAILS", repository={"url": url+"/source"},
                   install="PRIVATE_INDEX_COMMAND")]))
    padded = index.ljust(1024*1024, b" ")
    run(root, "--stdin", "plugin-community-import", "ours", sha(padded), "confirm-index", body=padded)
    larger = padded + b" "
    run(root, "--stdin", "plugin-community-import", "ours", sha(larger), "confirm-index", body=larger, code=64)
    result = run(root, "--stdin", "plugin-community-import", "ours", sha(index), "confirm-index", body=index)
    assert result["sources"][0]["entries"] == ["owned-example"]
    confirm(root, "plugin-community-versions", "ours", "not-indexed", code=1)
    bad = index.replace(b"https://", b"http://")
    run(root, "--stdin", "plugin-community-import", "ours", sha(bad), "confirm-index", body=bad, code=1)
    assert confirm(root, "plugin-community-remove", "ours")["removed"]
    assert run(root, "plugin-community-list")["sources"] == initial
    assert not run(root, "plugin-list")["plugins"]
    print("PASS data-only community index management, invalid URL and unknown package refused, no execution")


def grants(root):
    # 历史与待处理记录均为未授权的测试数据，不发放授权或触发模型工具。
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db, db:
        for i, (kind, source, name) in enumerate([("extension", "a", "owned"), ("mcp", "a", "owned"),
                                                  ("extension", "b", "owned"), ("extension", "a", "other")]):
            grant = db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,allowed,status) "
                               "VALUES('chat','PRIVATE_TOOL','PRIVATE_ARGS','PRIVATE_HASH',0,'denied')").lastrowid
            rid = db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,outcome,grant_id) "
                             "VALUES('chat','owned',?,?,'PRIVATE_TOOL','{}','committed','denied',?)",
                             (i+1, str(i), grant)).lastrowid
            db.execute("INSERT INTO tool_record_origins(record,kind,source,package,version,capability) "
                       "VALUES(?,?,?,?,?,?)", (rid, kind, source, name, "1.0", "PRIVATE_CAPABILITY"))
    with owner(root):
        assert not run(root, "plugin-grants", "a", "owned", "active")["grants"]
        denied, = run(root, "plugin-grants", "a", "owned", "history")["grants"]
        assert denied["id"] == 1 and denied["status"] == "denied" and not denied["allowed"]
        assert denied["version"] == "1.0" and denied["chat"] == "chat"
        assert denied["originKind"] == "extension" and denied["executionStatus"] == "denied"
        assert not run(root, "plugin-grants", "a", "owned", "history", denied["id"])["grants"]
        with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db, db:
            pending = db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,allowed,status) "
                                 "VALUES('chat','PRIVATE_TOOL','PRIVATE_ARGS','PRIVATE_HASH',0,'awaiting')").lastrowid
            tool = db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,grant_id) "
                              "VALUES('chat','owned',5,'new','PRIVATE_TOOL','{}','proposed',?)", (pending,)).lastrowid
            db.execute("INSERT INTO tool_record_origins(record,kind,source,package,version,capability) "
                       "VALUES(?,'extension','a','owned','2.0','PRIVATE_CAPABILITY')", (tool,))
        active, = run(root, "plugin-grants", "a", "owned", "active")["grants"]
        assert active["id"] == pending and active["status"] == "awaiting" and not active["allowed"]
        assert active["version"] == "2.0" and run(root, "plugin-grants", "a", "owned", "history")["grants"] == [denied]
        with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
            assert db.execute("SELECT allowed,status FROM grant_records WHERE id=?", (pending,)).fetchall() == [
                (0, "awaiting")]
    print("PASS GUI writer held, awaiting stays unapproved, exact denied-grant filter, excludes MCP, unrelated "
          "sources and private arguments")


def compatibility(root):
    from desktop_compatibility_engine import engine_copy
    assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
    installed_node = Path(os.environ["DUNLIN_TEST_NODE"]).resolve(strict=True)
    node = engine_copy(installed_node, root.parent/"original")
    target = engine_copy(installed_node, root.parent/"candidate")
    host = ("node-dsh", assets, node)
    foreign = engine_copy(installed_node, root/"untrusted-runtime")
    confirm(root, "plugin-compat-detect", assets, foreign, code=1)
    empty = root.parent/"empty"
    empty.mkdir()
    confirm(root, "plugin-compat-detect", empty, node, code=1)
    assert confirm(root, "plugin-compat-detect", assets, node)["action"] == "reuse"
    run(root, "plugin-compat-enable", assets, node, code=64, body=b"yes\n")
    run(root, "plugin-compat-enable", assets, node, code=1, answers=["no"])
    assert not run(root, "plugin-compat-status")["enabled"]
    ready = confirm(root, "plugin-compat-enable", assets, node)
    assert ready["state"] == "ready" and ready["enabled"] and ready["nodeConfigured"]
    path = package(root.parent, "owned-dsh", "node-dsh")
    row, = confirm(root, "plugin-import", path, *host)["plugins"]
    assert not row["enabled"] and info(row)["dsh"] == "0.2.1-rc.3"
    assert confirm(root, "plugin-enable", *bound(row), *host)["activationVerified"]
    print("PASS real fixed DSH assets, invalid assets, runtime detection, opt-in, local Node plugin activation")
    move = ("plugin-compat-switch", assets, node, "node", target)
    run(root, *move, answers=["yes", "no"], code=1)
    assert run(root, "plugin-compat-history")["transitions"] == []
    changed = run(root, *move, answers=["yes", "yes"])
    assert changed["generation"] == changed["plan"]["generation"] + 1
    affected, = changed["plan"]["affected"]
    assert affected["package"] == path.name and affected["sha256"] == info(row)["digest"]
    receipt, = run(root, "plugin-compat-history")["transitions"]
    assert receipt["state"] == "published" and receipt["oldStopped"] and receipt["id"] == changed["id"]
    confirm(root, "plugin-compat-enable", assets, node, code=1)
    rolled = run(root, "plugin-compat-switch", assets, target, "rollback", changed["id"], answers=["yes", "yes"])
    assert rolled["plan"]["rollback"] == changed["id"] and rolled["id"] != changed["id"]
    assert len(run(root, "plugin-compat-history")["transitions"]) == 2
    confirm(root, "plugin-compat-switch", assets, node, "rollback", changed["id"], code=1)
    assert not confirm(root, "plugin-compat-disable")["enabled"]
    print("PASS same-generation review, decline, saved transition, mismatched runtime rejected, rollback once")


@contextmanager
def private_catalog(root, registry=False):
    import http.server
    import shutil
    import ssl
    import threading

    base = root.parent
    paths, served = [], {}

    class Peer(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            if not isinstance(self.connection, ssl.SSLSocket):
                self.send_error(403)
                return
            paths.append(self.path)
            body = served.get(self.path)
            if body is None:
                self.send_error(404)
                return
            self.send_response(200)
            size = body.stat().st_size if isinstance(body, Path) else len(body)
            self.send_header("Content-Length", str(size))
            self.end_headers()
            if isinstance(body, Path):
                with body.open("rb") as stream:
                    shutil.copyfileobj(stream, self.wfile)
            else:
                self.wfile.write(body)

        def do_CONNECT(self):
            # 客户端写死了注册表地址。仅在回环测试中接受该固定握手并直接提供自有静态数据。
            # 不建立任何外连，不转发请求，不修改系统证书或生产客户端校验。
            if not registry or self.path != "registry.npmjs.org:443" or isinstance(self.connection, ssl.SSLSocket):
                self.send_error(403)
                return
            self.close_connection = True
            self.send_response_only(200, "Connection established")
            self.end_headers()
            self.wfile.flush()
            with tls.wrap_socket(self.connection, server_side=True) as channel:
                channel.settimeout(10)
                Peer(channel, self.client_address, self.server)

    cert, key, config = base/"tls.crt", base/"tls.key", base/"openssl.conf"
    names = "DNS:registry.npmjs.org" if registry else "IP:127.0.0.1,DNS:localhost"
    config.write_text("[req]\nprompt=no\ndistinguished_name=dn\nx509_extensions=ext\n"
                      "[dn]\nCN=localhost\n[ext]\nsubjectAltName=" + names + "\n"
                      "basicConstraints=critical,CA:TRUE\n")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-config", str(config), "-keyout", str(key), "-out", str(cert)], check=True, cwd=base,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(str(cert), str(key))
    with http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
        if not registry:
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        saved = {k: os.environ.get(k) for k in ("SSL_CERT_FILE", "NO_PROXY", "no_proxy", "HTTPS_PROXY", "https_proxy")}
        os.environ["SSL_CERT_FILE"] = str(cert)
        os.environ["NO_PROXY"] = os.environ["no_proxy"] = "127.0.0.1"
        if registry:
            os.environ["HTTPS_PROXY"] = os.environ["https_proxy"] = "http://127.0.0.1:" + str(server.server_port)
        try:
            yield "https://127.0.0.1:" + str(server.server_port), served, paths
        finally:
            server.shutdown()
            worker.join(timeout=5)
            assert not worker.is_alive()
            for k, value in saved.items():
                if value is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = value


def community_download(root):
    import base64
    import io
    import tarfile

    assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
    node = Path(os.environ["DUNLIN_TEST_NODE"]).resolve(strict=True)
    package_name = "dunlin-q21-owned"
    repository = "https://example.invalid/owned"
    tag = "1.0.2"
    index = encode(dict(format=1, plugins=[dict(name=package_name, repository=dict(url=repository))]))
    confirm(root, "plugin-community-add", "owned", "PRIVATE_LABEL", repository+"/index")
    run(root, "--stdin", "plugin-community-import", "owned", sha(index), "confirm-index", body=index)
    files = {"package.json": encode(dict(name=package_name, version=tag, main="index.js")),
             "index.js": b"exports.apply = function () {};\n"}
    content = io.BytesIO()
    with tarfile.open(fileobj=content, mode="w:gz", format=tarfile.USTAR_FORMAT) as artifact:
        for filename, payload in files.items():
            item = tarfile.TarInfo("package/" + filename)
            item.size = len(payload)
            artifact.addfile(item, io.BytesIO(payload))
    archive = content.getvalue()
    integrity = "sha512-" + base64.b64encode(hashlib.sha512(archive).digest()).decode()
    listing = "/"+package_name
    version = listing+"/"+tag
    binary = listing+"/-/bundle.tgz"
    with private_catalog(root, registry=True) as (_, served, paths):
        versions = ("plugin-community-versions", "owned", package_name)
        install = ("plugin-community-install", "owned", package_name, tag, "node-dsh", assets, node)
        meta = {"name": package_name, "repository": repository+"-other", "dist-tags": {"latest": tag},
                "versions": {tag: {}, "1.0.0": {}}}
        served[listing] = encode(meta)
        run(root, *versions, answers=["no"], code=1)
        run(root, *install, answers=["no"], code=1)
        assert paths == []
        confirm(root, *versions, code=1)
        assert paths == [listing]
        meta["repository"] = {"url": "git+"+repository+".git"}
        served[listing] = encode(meta)
        assert confirm(root, *versions)["versions"] == [tag, "1.0.0"]
        offered = dict(name=package_name, version=tag, repository=repository,
                       dist=dict(integrity=integrity, tarball="https://registry.npmjs.org"+binary))
        served[version] = encode(offered)
        served[binary] = archive+b"invalid"
        confirm(root, *install, code=1)
        assert paths == [listing, listing, version, binary] and not run(root, "plugin-list")["plugins"]
        served[binary] = archive
        row = confirm(root, *install)["plugin"]
        assert paths == [listing, listing, version, binary, version, binary]
        assert reference(row) == ("npm:"+package_name, package_name, tag+"+dunlin.3")
        assert info(row)["upstreamVersion"] == tag and info(row)["host"] == "node-dsh"
        assert not row["enabled"] and not row["bindingEnabled"]
        with owner(root), closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
            assert db.execute("SELECT count(*) FROM extension_calls").fetchone() == (0,)
        assert confirm(root, "plugin-remove", *reference(row)[:2])["removed"]
        print("PASS local npm metadata, cancellation, repository mismatch, SHA-512 denial, verified disabled "
              "installation, no activation or install commands", paths)


def downloads(root):
    with private_catalog(root) as (url, served, paths):
        signed_source(root, "net", url+"/catalog")
        base = manifest("package-base")
        plugin = manifest("package-python", "python")
        plugin["dependencies"] = [dict(packageId=base["packageId"], version=base["version"])]
        first, served["/package-base"] = create_archive(url, base, {"dunlin.json": encode(base)})
        entry, payload = create_archive(url, plugin, {"dunlin.json": encode(plugin),
                                        "main.py": b"def activate(api, config):\n    pass\n"})
        served["/package-python"] = b"{}"
        served["/catalog"] = signed(1, [first, entry]).encode()
        confirm(root, "plugin-source-refresh", "net")
        ref = ("net", plugin["packageId"], plugin["version"])
        run(root, "plugin-plan", *ref, code=1)
        plan = confirm(root, "plugin-plan", *ref, *python_host)
        assert [i["package"] for i in plan["items"]] == ["package-base", "package-python"]
        install = ("plugin-install", *ref, plan["planDigest"], *python_host)
        run(root, *install, answers=["no"], code=1)
        assert paths == ["/catalog"]
        confirm(root, *install, code=1)
        assert paths == ["/catalog", "/package-base", "/package-python"]
        assert not run(root, "plugin-list")["plugins"]
        served["/package-python"] = payload
        installed = confirm(root, *install)
        assert [i["reused"] for i in installed["items"]] == [False, False]
        assert not installed["plugin"]["enabled"] and len(run(root, "plugin-list")["plugins"]) == 2
        assert confirm(root, "plugin-enable", *bound(installed["plugin"]), *python_host)["activationVerified"]
        assert confirm(root, "plugin-remove", "catalog:net", "package-base")["removed"]
        confirm(root, "plugin-enable", *bound(installed["plugin"]), *python_host, code=1)
        served["/community"] = encode(dict(format=1, plugins=[
            dict(name="index-name", repository=dict(url=url+"/repo"), install="PRIVATE_INDEX_COMMAND")]))
        confirm(root, "plugin-community-add", "local-index", "PRIVATE_LABEL", url+"/community")
        result = confirm(root, "plugin-community-sync", "local-index")
        assert result["sources"][0]["entries"] == ["index-name"]
        print("PASS loopback HTTPS refresh, Python dependency plan, denied transfer, digest failure with no "
              "partial install, approved plan, missing dependency rejection and index sync", paths)


def assets_download(root):
    assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
    node = Path(os.environ["DUNLIN_TEST_NODE"]).resolve(strict=True)
    archive = root.parent/"engine.bin"
    packed = json.loads(subprocess.check_output(["sh", str(repo/"scripts/package-dsh-engine-assets.sh"),
                                                 str(assets), str(archive)], cwd=repo))
    assert archive.stat().st_size > 12*1024*1024
    with private_catalog(root) as (url, served, paths):
        signed_source(root, "engine", url+"/catalog")
        version = dict(version="1.0.0", digest=packed["digest"], manifestDigest=packed["manifestDigest"],
                       artifactSource=dict(type="https_immutable_archive", format=packed["format"], url=url+"/bundle"),
                       platforms=["macos", "linux"], architectures=["arm64", "x86_64"], dependencies=[],
                       capabilities=[], engines=dict(dunlin="desktop@1", host="node-dsh", dsh="0.2.1-rc.3"))
        entry = dict(packageId="engine-owned", kind="engine-assets", displayName="PRIVATE_ENGINE",
                     publisher="Owned", license="MIT", versions=[version])
        served["/catalog"] = signed(1, [entry]).encode()
        served["/bundle"] = archive
        confirm(root, "plugin-source-refresh", "engine")
        install = ("plugin-assets-install", "engine", entry["packageId"], "1.0.0")
        confirm(root, *install, bad_hash, code=1)
        assert paths == ["/catalog"]
        downloaded = confirm(root, *install, version["digest"])
        assert paths == ["/catalog", "/bundle"] and downloaded["assetDigest"] == packed["manifestDigest"]
        assert not run(root, "plugin-compat-status")["enabled"]
        confirm(root, "plugin-compat-enable", assets, node)
        switch = ("plugin-compat-switch", assets, node, "assets", downloaded["assetDigest"])
        changed = run(root, *switch, answers=["yes", "yes"])
        assert changed["plan"]["target"]["assetDigest"] == downloaded["assetDigest"]
        confirm(root, "plugin-compat-disable")
        withdraw = dict(packageId=entry["packageId"], version="1.0.0", reason="PRIVATE_WITHDRAWAL")
        verify(root, "engine", signed(2, [entry], [withdraw]))
        confirm(root, *install, version["digest"], code=1)
        assert paths == ["/catalog", "/bundle"]
        print("PASS signed engine download, manifest digest, separate two-stage switch and withdrawal", packed)


def identity_change(root):
    body = b'{"tag":"PRIVATE_CONFIG"}'
    item, = run(root, "plugin-import", package(root.parent, "identity-owned"))["plugins"]
    ref = reference(item)
    old = run(root, "plugin-config", *ref)["hash"]
    args = ("--stdin", "plugin-config-save", *ref, old, sha(body), "confirm-replace")
    # 管道写端仍打开而已写字节被读完，证明命令已跨过首次身份检查且仍在等待 EOF。
    read_fd, write_fd = os.pipe()
    try:
        os.write(write_fd, body)
        with subprocess.Popen(command(root, "local", args), cwd=root.parent, stdin=read_fd,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as waiting:
            try:
                until = time.monotonic()+10
                while select.select([read_fd], [], [], 0)[0]:
                    assert waiting.poll() is None and time.monotonic() < until
                    time.sleep(.01)
                assert waiting.poll() is None
                cat = sdk.dc_identity_open(os.fsencode(root))
                assert cat
                try:
                    rows = data(sdk.dc_identity_request(cat, encode(dict(op="create", id="other", name="Other",
                                                                         kind="person", members=[]))))
                    other = next(row for row in rows if row["id"] == "other")
                    db = sdk.dc_open(os.fsencode(other["directory"]))
                    assert db
                    sdk.dc_close(db)
                    rows = data(sdk.dc_identity_request(cat, encode(dict(op="select", id="other", epoch=other["epoch"]))))
                    assert run(root, "plugin-grants", "s", "p", "active", identity="other")["grants"] == []
                    local_row = next(row for row in rows if row["id"] == "local")
                    data(sdk.dc_identity_request(cat, encode(dict(op="select", id="local", epoch=local_row["epoch"]))))
                finally:
                    sdk.dc_identity_close(cat)
                os.close(write_fd)
                write_fd = None
                out, err = waiting.communicate(timeout=15)
                check(args, waiting.returncode, 69, out, err)
            finally:
                if waiting.poll() is None:
                    waiting.kill()
                    waiting.wait()
    finally:
        os.close(read_fd)
        if write_fd is not None:
            os.close(write_fd)
    assert run(root, "plugin-config", *ref)["hash"] == old
    print("PASS no stdin lease, identity changed away and back while awaiting EOF, no stale write")


def integrity(root):
    package_path = package(root.parent, "owned-integrity", "python")
    row, = confirm(root, "plugin-import", package_path, *python_host)["plugins"]
    # 独立 Python SQLite 最后关闭会移除 SDK 为只读者保留的 WAL 和 SHM。
    # 先保持真实 SDK 连接，再查询受控包路径，模拟桌面正常关闭。
    with owner(root), closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        installed = Path(db.execute("SELECT path FROM extension_versions").fetchone()[0])
    assert root.resolve() in installed.resolve().parents
    installed_file = installed/"main.py"
    installed_file.chmod(0o600)
    installed_file.write_text("def activate(api, config):\n    pass\n")
    confirm(root, "plugin-enable", *bound(row), *python_host, code=1)
    damaged, = run(root, "plugin-list")["plugins"]
    assert info(damaged)["quarantined"] and not damaged["enabled"]
    assert info(damaged)["reason"] == "extension_integrity_failed"
    confirm(root, "plugin-recover", *bound(row), *python_host, code=1)
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        assert db.execute("SELECT count(*) FROM extension_calls").fetchone() == (0,)
    print("PASS altered stored Python package denied before activation and kept isolated")


def stale_confirmation(root):
    path = package(root.parent, "owned-change")
    row, = run(root, "plugin-import", path)["plugins"]
    ref = reference(row)
    old = run(root, "plugin-config", *ref)["hash"]

    def change_config(prompt):
        # 等待用户决定时不应阻止另一个客户端修改仍处于停用状态的包。
        assert ref[1].encode() in prompt
        assert old.encode() in prompt and b"permissions theme" in prompt
        assert save(root, ref, old, b'{"tag":"PRIVATE_NEW"}')["hash"] != old

    confirm(root, "plugin-enable", *bound(row), before_confirm=change_config, code=1)
    assert run(root, "plugin-list")["plugins"] == [row]

    def add_version(prompt):
        assert b"ALL versions" in prompt
        package(root.parent, path.name, version="2.0.0")
        assert len(run(root, "plugin-import", path)["plugins"][0]["versions"]) == 2

    confirm(root, "plugin-remove", *ref[:2], before_confirm=add_version, code=1)
    after, = run(root, "plugin-list")["plugins"]
    assert len(after["versions"]) == 2 and not after["enabled"]
    assert confirm(root, "plugin-remove", *ref[:2])["removed"]
    print("PASS configuration and version set changed during confirmation, stale activation and deletion rejected")


if __name__ == "__main__":
    os.umask(0o077)
    cases = [controls, local, python_plugins, markets, grants, identity_change, integrity, stale_confirmation]
    if os.environ.get("DUNLIN_TEST_PLUGIN_HTTPS") == "1":
        cases.append(downloads)
    else:
        print("UNVERIFIED HTTPS loopback disabled, set DUNLIN_TEST_PLUGIN_HTTPS=1")
    if os.environ.get("DUNLIN_TEST_DSH_ASSETS") and os.environ.get("DUNLIN_TEST_NODE"):
        cases.append(compatibility)
        if os.environ.get("DUNLIN_TEST_PLUGIN_HTTPS") == "1":
            cases.extend([assets_download, community_download])
    else:
        print("UNVERIFIED optional DSH tests require DUNLIN_TEST_DSH_ASSETS and DUNLIN_TEST_NODE")
    if sys.argv[3:]:
        requested = sys.argv[3:]
        cases = [case for case in cases if case.__name__ in requested]
        assert len(cases) == len(requested), "unknown or unavailable case"
    print("CLI", hashlib.sha256(Path(cli).read_bytes()).hexdigest(),
          "SDK", hashlib.sha256(Path(sys.argv[2]).read_bytes()).hexdigest(), flush=True)
    for case in cases:
        with tempfile.TemporaryDirectory(prefix="dunlin-plugin-cli-") as folder:
            path = Path(folder).resolve()
            identity = path/"state"
            identity.mkdir(mode=0o700)
            for variable in ("HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "CFFIXED_USER_HOME"):
                os.environ[variable] = str(path)
            with owner(identity):
                pass
            print("START", case.__name__, flush=True)
            case(identity)
    print("PASS", len(cases), "plugin CLI groups")
