"""从隔离合成库读取升级记录。只检查文件元数据，不把路径交给显示程序。"""
import tempfile
from pathlib import Path
from cli_desktop_transcript import owner, database, run, sdk

cmd = "session-migration"
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve() / "desktop"
    root.mkdir(mode=0o700)
    with owner(root) as (_, store):
        assert sdk.dc_bind_identity(store, b"local")
        first = run(root, cmd)
        assert first["kind"] == "initial_format" and first["backup"] == ""
        assert first["identity"] == "local" and first["version"] == 1 and first["created"] > 0
        assert first["backupExists"] is False and first["backupBytes"] == 0
        run(root, cmd, identity="other", code=69)
        run(root, cmd, "extra", code=64)
        run(root, "--stdin", cmd, code=64)
        run(root, "--revision", "1", cmd, code=64)
    assert first == run(root, cmd)
    path = "Backups/before-chat-workspaces-v1-Q21abc.sqlite"
    file = root / path
    file.parent.mkdir(mode=0o700, exist_ok=True)
    file.write_bytes(b"test")
    file.chmod(0o600)
    with database(root) as db:
        with db:
            db.execute("UPDATE desktop_workspace_migration SET kind='upgrade_backup',backup=?,backup_bytes=4", (path,))
        row = run(root, cmd)
        assert row == dict(first, kind="upgrade_backup", backup=path, backupBytes=4, backupExists=True)
        file.write_bytes(b"other")
        assert run(root, cmd) == dict(row, backupExists=False)
        assert file.read_bytes() == b"other"
        with db:
            db.execute("UPDATE desktop_workspace_migration SET backup='invalid'")
        run(root, cmd, code=1)
        with db:
            db.execute("UPDATE desktop_workspace_migration SET kind='prior_guard_record_missing',backup='',backup_bytes=0")
        assert run(root, cmd) == dict(first, kind="prior_guard_record_missing")
    print("PASS current identity, same read under writer, initial, backup, size mismatch, invalid path, missing guard")
