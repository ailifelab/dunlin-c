"""编译实际面板和审批回调，无需启动主应用。离屏 NSPanel 二进制可单独运行。"""
from pathlib import Path
import hashlib
import os
import resource
import subprocess
import sys

repo = Path.cwd()
assert repo == Path(__file__).resolve().parents[2] and sys.platform == "darwin"
assert len(sys.argv) == 2 and sys.argv[1].isascii() and sys.argv[1].isalnum()
os.umask(0o077)
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
root = repo / ".tmp/q22-approvals"
out = root / sys.argv[1]
assert out == out.resolve()
for d in ("home", "tmp"):
    (out / d).mkdir(parents=True)
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(root / "cache"))
src = repo / "dunlin-copilot/macos/Sources"
app = src / "DunlinApp"
panel = app / "Agent/ToolApprovalPanel.swift"
lib = repo / "build/q21-fx11/libdunlin-test.dylib"
swift = Path(env["DEVELOPER_DIR"]) / "Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"


def identify(path):
    print(hashlib.sha256(path.read_bytes()).hexdigest(), path, flush=True)


def extract(path, first, after):
    data = (app / path).read_text()
    start = data.index(first)
    return data[start:data.index(after, start)]


types = out / "Callbacks.swift"
types.write_text("\n".join([
    "import Foundation", "import CDesktop",
    extract("Providers/Models.swift", "struct ToolApprovalAudit:", "struct StoredGrant:"),
    extract("Agent/GrantCancellation.swift", "final class NativeGrantCancellation", "struct GrantCancellationOwner"),
    extract("Platform/CredentialAndCallbacks.swift", "final class NativeApproval:", "enum ModelCredentialError:"),
]))
for path in (Path(__file__), panel, types, lib):
    identify(path)
for fixture in (Path("tests/macos_turn_class_authorization.swift"), Path("tests/q22-approvals/turn.swift"),
                Path("tests/q22-approvals/panel.swift")):
    binary = out / fixture.stem
    identify(fixture)
    command = [swift, "-swift-version", "5", "-target", "arm64-apple-macos26.0", "-parse-as-library",
               "-module-cache-path", root / "cache", "-I", src / "CDesktop", "-Xcc", "-Iinclude",
               "-Xcc", "-Ibuild/native-deps/macos26/include", panel, types, fixture, lib, "-o", binary]
    subprocess.run(command, env=env, check=True, timeout=100)
    identify(binary)
    if fixture.stem != "panel":
        subprocess.run([binary], env=env, check=True, timeout=20)
