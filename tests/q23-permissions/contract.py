"""独立验证共用的持久会话契约，参数为随包命令、同包动态库及可选的私有重编目录标签。"""
from contextlib import closing
import ctypes as C
import hashlib
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from permissions import cli, engine, grants, home, identity, log, trace


def exercise_private(directory):
    from shell import Host, plain, signed
    patch = directory / "libfix.dylib"
    host = C.CDLL(str(patch))
    for name in ("dc_read_identity_view", "dc_workspace_request"):
        previous, latest = getattr(grants.sdk, name), getattr(host, name)
        latest.argtypes, latest.restype = previous.argtypes, previous.restype
        assert C.cast(previous, C.c_void_p).value != C.cast(latest, C.c_void_p).value
        setattr(grants.sdk, name, latest)

    class Private(Host):
        # 私有宿主只编译了新命令模块。读取原有聊天策略仍调用未离开包的 Command。
        def command(self, args, identity):
            if args[0] == "permissions":
                return [cli, "--desktop-data", self.root, "--json", "--identity", identity, *args]
            return super().command(args, identity)

    for path in (Path(grants.__file__), plain, signed, patch):
        log("SHA256", path, hashlib.sha256(path.read_bytes()).hexdigest())
    for binary, expected in ((plain, False), (signed, True)):
        assert grants.shell_host(binary) is expected
        grants.cli = str(binary)
        with tempfile.TemporaryDirectory(prefix="ct") as base, closing(Private(Path(base).resolve())) as f:
            f.target = binary
            grants.shell(f)


if __name__ == "__main__":
    before = identity()
    log("INPUT", sys.argv, before)
    assert grants.shell_host(cli) and grants.shell_host(engine)
    assert not grants.shell_host(sys.executable)
    log("SIGNATURE", "signed command and engine with sandboxed project helper, unpackaged Python SDK host")
    with trace():
        if len(sys.argv) == 4:
            assert sys.argv[3].isalnum()
            exercise_private(home / sys.argv[3])
        else:
            assert len(sys.argv) == 3
            grants.run_cases([grants.shell])
    assert before == identity()
    log("PASS", "independent persistent shell capability and readback")
