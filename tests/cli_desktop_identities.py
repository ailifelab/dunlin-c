"""在新建的临时目录中核验命令操作、桌面目录服务和实际会话库的一致性。"""
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile

from cli_desktop_controls import I, P, S, cli, data, encode, invoke, sdk

sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I


def run(root, *args, active="local", code=0):
    reply = invoke(root, "--json", "--identity", active, *args, code=code)
    wire = json.dumps(reply, ensure_ascii=False)
    assert str(root) not in wire and '"directory"' not in wire
    return reply


def reviewed(root, active, epoch, command, target, answer, rc, during=None):
    # 只确认这套测试自己创建的身份变更，不启动模型或批准工具动作。
    args = [cli, "--desktop-data", str(root), "--identity", active, "--json", "--revision",
            str(epoch), command, target]
    mark = b"[y/N]" if command == "identity-switch" else b"full profile name"
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(args, cwd=root.parent, stdin=slave, stdout=subprocess.PIPE, stderr=slave) as proc:
            try:
                prompt = b""
                while mark not in prompt:
                    assert select.select([master], [], [], 6)[0], (args, prompt, proc.poll())
                    prompt += os.read(master, 4096)
                assert target.encode() in prompt and os.fsencode(root) not in prompt
                if during:
                    during()
                os.write(master, answer.encode() + b"\n")
                out, _ = proc.communicate(timeout=8)
                result = json.loads(out)
                assert proc.returncode == rc, (args, result, proc.returncode)
                return result
            finally:
                if proc.poll() is None:
                    proc.terminate()
    finally:
        os.close(master)
        os.close(slave)


def catalog(root):
    c = sdk.dc_identity_open(os.fsencode(root))
    assert c
    try:
        return data(sdk.dc_identity_request(c, encode(dict(op="list"))))
    finally:
        sdk.dc_identity_close(c)


def initial(root):
    invoke(root, "identity-current", code=69)
    assert not list(root.iterdir())
    invoke(root, "identity-init", code=64)
    run(root, "identity-init", active="other", code=64)
    local = run(root, "identity-init")
    assert local["epoch"] == 1 and local["identity"] == "local"
    assert invoke(root, "identity-current") == local
    run(root, "identity-init", code=69)
    run(root, "identity-add", "work", "工作")
    run(root, "identity-add", "work", "不能覆盖", code=1)
    run(root, "identity-add", "bad", "工作", code=1)
    assert not (root / "Identities/bad").exists()
    run(root, "identity-add", "bad", "bad\nname", code=64)
    run(root, "identity-add", "bad", "共享", "shared", "local", "local", code=64)
    run(root, "identity-add", "bad", "共享", "shared", "unknown", code=1)
    run(root, "identity-add", "family", "共用", "shared", "local", "work")
    run(root, "identity-list", "0", "0", code=64)
    run(root, "identity-list", "0", "101", code=64)
    page = run(root, "identity-list", "0", "2")
    assert page["has_more"] and page["next_offset"] == 2
    tail = run(root, "identity-list", "2")
    assert not tail["has_more"] and tail["next_offset"] == 3
    rows = page["identities"] + tail["identities"]
    assert rows == invoke(root, "identity-list")["identities"]
    assert [r["id"] for r in rows] == [r["id"] for r in catalog(root)]
    assert next(r for r in rows if r["id"] == "family")["members"] == ["local", "work"]
    assert sum(bool(r["selected"]) for r in rows) == 1
    print("PASS initialize, unique names, reserved members and private paged output")


def conflicts(root):
    rev = ("--revision", "1")
    run(root, "identity-remove", "work", code=64)
    run(root, *rev, "identity-switch", "work", code=64)
    run(root, "--revision", "2", "identity-remove", "family", code=69)
    for target in ("local", "work"):
        run(root, *rev, "identity-remove", target, code=1)
    run(root, *rev, "identity-remove", "family")
    run(root, *rev, "identity-remove", "work")
    run(root, *rev, "identity-restore", "family", code=1)
    assert sum(r["hidden"] for r in catalog(root)) == 2
    run(root, *rev, "identity-restore", "work")
    run(root, *rev, "identity-restore", "family")
    c = sdk.dc_identity_open(os.fsencode(root))
    assert c
    try:
        run(root, "identity-list")
        run(root, "identity-add", "another", "忙碌", code=69)
        run(root, *rev, "identity-remove", "family", code=69)
    finally:
        sdk.dc_identity_close(c)
    reviewed(root, "local", 1, "identity-switch", "work", "n", 1)
    reviewed(root, "local", 1, "identity-switch", "work", "y", 69,
             lambda: run(root, "identity-add", "during", "确认期间增加"))
    store = sdk.dc_open(os.fsencode(root / "Identities/work"))
    assert store
    try:
        reviewed(root, "local", 1, "identity-switch", "work", "y", 69)
    finally:
        sdk.dc_close(store)
    assert invoke(root, "identity-current")["epoch"] == 1
    print("PASS dependencies, hide/restore, held writer, decline and concurrent catalog change")


def binding(root):
    run(root, "identity-add", "bad", "绑定错误")
    bad = root / "Identities/bad"
    store = sdk.dc_open(os.fsencode(bad))
    assert store
    try:
        assert sdk.dc_bind_identity(store, b"other")
    finally:
        sdk.dc_close(store)
    reviewed(root, "local", 1, "identity-switch", "bad", "y", 69)
    run(root, "identity-add", "alias", "目录别名")
    alias = root / "Identities/alias"
    alias.rename(root / "Identities/original")
    alias.symlink_to(root / "Identities/work", target_is_directory=True)
    reviewed(root, "local", 1, "identity-switch", "alias", "y", 69)
    assert invoke(root, "identity-current")["identity"] == "local"
    print("PASS wrong store owner and aliased profile keep the prior selection")


def switching(root):
    run(root, "session-add", "same", "本机私有")
    now = reviewed(root, "local", 1, "identity-switch", "work", "y", 0)
    assert now["identity"] == "work" and now["epoch"] == 2
    assert next(r for r in catalog(root) if r["selected"])["id"] == "work"
    for what in ("sessions", "identity-list", "identity-current"):
        run(root, what, code=69)
    run(root, "--revision", "2", "identity-remove", "local", active="work", code=1)
    assert run(root, "sessions", active="work")["chats"] == []
    run(root, "session-add", "same", "工作私有", active="work")
    now = reviewed(root, "work", 2, "identity-switch", "local", "y", 0)
    assert now["identity"] == "local" and now["epoch"] == 3
    assert run(root, "session", "same")["session"]["title"] == "本机私有"
    run(root, "--revision", "1", "identity-remove", "family", code=69)
    run(root, "--revision", "3", "identity-remove", "family")
    run(root, "--revision", "3", "identity-remove", "work")
    run(root, "--revision", "3", "identity-restore", "work")
    reviewed(root, "local", 3, "identity-switch", "work", "yes", 0)
    assert run(root, "session", "same", active="work")["session"]["title"] == "工作私有"
    reviewed(root, "work", 4, "identity-switch", "local", "y", 0)
    print("PASS real switch, stale epoch, same chat ID, restart and restored history")


def protection(root):
    if sys.platform != "darwin":
        run(root, "identity-guest-add", code=64)
        run(root, "--revision", "5", "identity-purge", "family", code=64)
        return
    run(root, "identity-guest-add", code=64)
    run(root, "--revision", "5", "identity-guest-promote", "family", "abc", code=64)
    run(root, "--revision", "5", "identity-purge", "family", code=64)
    reviewed(root, "local", 5, "identity-purge", "family", "wrong", 1)
    assert (root / "Identities/family").is_dir()
    reviewed(root, "local", 5, "identity-purge", "family", "共用", 0)
    assert not (root / "Identities/family").exists()
    assert not any(r["id"] == "family" for r in catalog(root))
    # 临时根内的锁定标记保持到销毁测试目录，验证 CLI 无法切换回完整身份。
    (root / "guest.locked").write_bytes(b"guest")
    for what in ("sessions", "identity-list", "identity-current", "models"):
        run(root, what, code=69)
    run(root, "identity-add", "denied", "锁定", code=69)
    assert not (root / "Identities/denied").exists()
    print("PASS macOS terminal-only administration, exact removal confirmation and guest lock")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dunlin-profiles-") as d:
        base = Path(d).resolve()
        root = base / "fresh"
        root.mkdir(mode=0o700)
        for test in (initial, conflicts, binding, switching, protection):
            test(root)
        other = base / "other"
        other.mkdir(mode=0o700)
        (other / "keep").write_text("one")
        run(other, "identity-init", code=69)
        assert [p.name for p in other.iterdir()] == ["keep"]
