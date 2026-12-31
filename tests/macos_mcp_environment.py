"""macOS 共用写入口。仅保存隔离配置，不启动 MCP，不使用凭据。参数为 CLI 和 SDK。"""
from pathlib import Path
import sys
import tempfile

from cli_desktop_tools import base_case, encode, owner, request, sdk, take


def check(folder):
    root = base_case(folder)
    target = folder / "owned"
    target.mkdir(mode=0o700)
    alias = folder / "alias"
    alias.symlink_to(target)
    with owner(root) as (db, _):
        def save(env, enabled=False, error=None, revision=None):
            old = request(db, "mcp.list")
            row = dict(serverName="peer", transport="stdio", enabled=enabled,
                       command="/usr/bin/true", cwd=str(folder), args=[], env=env)
            payload = dict(op="mcp.save", revision=revision or old["revision"], servers=[row])
            result = take(sdk.dc_workspace_request(db, encode(payload)))
            current = request(db, "mcp.list")
            if error:
                assert not result["ok"] and result["error"] == error, result
                assert current == old
            else:
                assert result["ok"] and current == dict(revision=old["revision"] + 1, servers=[row])

        save({})
        for value in (".:/usr/bin", "/usr/bin:", ":/usr/bin", str(alias), "/usr/bin::/bin"):
            save(dict(PATH=value), error="mcp_environment_invalid")
        save(dict(LD_PRELOAD="rejected"), error="invalid_mcp_configuration")
        save(dict(LANG="bad locale"), error="mcp_environment_invalid")
        save(dict(ELECTRON_RUN_AS_NODE="0"), error="mcp_environment_invalid")
        env = dict(PATH="/usr/bin", TMPDIR=str(target))
        save(env, enabled=True, error="mcp_environment_requires_disable")
        save(env, revision=1, error="mcp_configuration_changed")
        save(env)
        # 保存时可用的路径，在启用时可能已经不再可信。停用仍须可用。
        target.chmod(0o770)
        save(env, enabled=True, error="mcp_environment_invalid")
        target.chmod(0o700)
        save(env, enabled=True)
        save({}, enabled=True, error="mcp_environment_requires_disable")
        target.chmod(0o770)
        save(env)
        save({})
        assert request(db, "mcp.list")["revision"] == 6
        print("PASS macOS MCP unsafe values, stale revision, separate enable, recheck, disable and clear")


if __name__ == "__main__":
    assert __debug__ and sys.platform == "darwin"
    with tempfile.TemporaryDirectory() as scratch:
        check(Path(scratch).resolve())
