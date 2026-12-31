"""用真实桌面租约检查离线服务商查询。只创建合成数据，不读取系统凭据。"""
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import tempfile

from cli_desktop_controls import I, P, S, data, encode, invoke, sdk, take


def snapshot(root):
    # SQLite 读者也会更新共享内存的读标记，单独核对所有持久内容及 WAL。
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file() and not p.name.endswith("-shm")}


def check(root, principal):
    root.mkdir(mode=0o700)
    path = os.fsencode(root)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I

    sdk.dc_identity_snapshot.argtypes, sdk.dc_identity_snapshot.restype = [S], P

    def call(provider="p", revision=1, identity="local", command="provider-check", code=0):
        return invoke(root, "--json", "--identity", identity, "--revision", str(revision),
                      command, provider, code=code)

    with ExitStack() as stack:
        catalog = sdk.dc_identity_open(path)
        assert catalog
        stack.callback(sdk.dc_identity_close, catalog)
        store = sdk.dc_open(path)
        assert store
        stack.callback(sdk.dc_close, store)
        if principal:
            assert sdk.dc_bind_identity(store, principal)
        route = dict(endpoint="http://127.0.0.1:9/private-route", protocolName="chat")
        providers = [dict(route, id="p", name="Fixture", authentication="none"),
                     dict(route, id="keyed", name="Other", authentication="bearer",
                          credentialID="secret-reference", credentialRevision=1)]
        saved = data(sdk.dc_workspace_request(store, encode(dict(op="config.save", revision=0,
                                                                  providers=providers, models=[]))))
        assert saved["revision"] == 1

    for identity_lock, store_lock in ((True, True), (True, False), (False, True), (False, False)):
        with ExitStack() as stack:
            if identity_lock:
                catalog = sdk.dc_identity_open(path)
                assert catalog
                stack.callback(sdk.dc_identity_close, catalog)
            if store_lock:
                store = sdk.dc_open(path)
                assert store
                stack.callback(sdk.dc_close, store)
            # Linux 上 SQLite 首个只读连接也可能建立零长度 WAL。先单独核验
            # 同库 SDK 的首次打开，再逐字节核对 CLI 前后全部持久文件和 WAL。
            cold = snapshot(root)
            assert data(sdk.dc_read_view(path, b'{"op":"config.list"}'))["revision"] == 1
            assert take(sdk.dc_identity_snapshot(path))
            before = snapshot(root)
            for wal, locked in (("conversations.sqlite-wal", store_lock), ("identities.sqlite-wal", identity_lock)):
                if wal in before and wal not in cold:
                    assert not locked and before[wal] == hashlib.sha256(b"").hexdigest()
                    cold[wal] = before[wal]
                    print("PASS first SDK read created only an empty SQLite WAL", wal)
            assert before == cold
            if principal == b"local":
                for _ in range(2):
                    assert call() == dict(identity="local", id="p", revision=1, credential="not_required")
                call(revision=2, code=69)
                call(identity="other", code=69)
                call("missing", code=1)
                if identity_lock or store_lock:
                    call("keyed", code=69)
                    call(command="provider-test", code=69)
                    call(command="provider-usage", code=69)
            else:
                call(code=69)
            # 租约抢占被拒绝后，SQLite 最后一个写连接关闭会清掉空 WAL。
            # 先验证确实只有空 WAL 消失，再用同样的 SDK 读取恢复可比的锁状态。
            actual = snapshot(root)
            if actual != before:
                assert store_lock and not identity_lock and before["identities.sqlite-wal"] == hashlib.sha256(b"").hexdigest()
                assert actual == {k: v for k, v in before.items() if k != "identities.sqlite-wal"}
                assert take(sdk.dc_identity_snapshot(path))
            after = snapshot(root)
            assert after == before, [(k, before.get(k), after.get(k)) for k in before.keys() | after.keys()
                                     if before.get(k) != after.get(k)]
            print("PASS", principal, "identity_lock", identity_lock, "store_lock", store_lock)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="q21-ledger-") as tmp:
        base = Path(tmp).resolve()
        for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "TMPDIR"):
            os.environ[key] = str(base)
        for name, principal in (("bound", b"local"), ("unbound", None), ("mismatch", b"other")):
            check(base / name, principal)
