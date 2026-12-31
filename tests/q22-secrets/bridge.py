"""只提取现有 Swift 账号目录分支。直接链接局部 C 对象，不启动 SwiftUI 或真实密钥库。"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
out = root / ".tmp/q22-secrets"
assert Path(os.environ["HOME"]).resolve() == out / "home"
assert Path(os.environ["TMPDIR"]).resolve() == out / "tmp"
providers = root / "dunlin-copilot/macos/Sources/DunlinApp/Providers"
tool = Path(os.environ["DEVELOPER_DIR"]) / "Toolchains/XcodeDefault.xctoolchain/usr/bin"


def section(name, start, end):
    text = (providers / (name + ".swift")).read_text()
    left = text.index(start)
    return text[left:text.index(end, left)]


source = "\n".join([
    "import Foundation\nimport CDesktop",
    section("ProviderModelSelection", "struct ProviderModelChoice:", "  var uniqueModels:") + "}",
    section("PlanAccountView", "struct PlanAccountState:", "final class PlanAccountStore:"),
    section("DeepSeekAccountView", "struct DeepSeekAccountState:", "final class DeepSeekAccountStore:"),
    "enum SettingsValidation {",
    section("ProviderConfigurationView", "  static func accountIssue(", "  static func belongs("), "}",
    section("ModelInventoryField", "func fetchNativeModelInventory(", "  let token: String"),
    '  preconditionFailure("只允许内存账号夹具")\n}',
    Path(__file__).with_suffix(".swift").read_text()
])
file = out / "bridge.swift"
file.write_text(source)
binary = out / "bin/bridge"
lib = root / "build/desktop/xcode-Debug"
native = root / "build/native-deps/macos26/lib"
cmd = [tool/"swiftc", "-swift-version", "5", "-warnings-as-errors", "-parse-as-library", "-module-cache-path",
       out/"bridge-cache", "-I", providers.parents[1]/"CDesktop", "-I", root/"include", file,
       out/"plan_account.o", out/"deepseek_account.o", lib/"libdunlin.a", lib/"libdunlin-kernel.a",
       lib/"libdunlin-desktop.a", native/"libjson-c.a", root/"build/native-deps/media-current/lib/libcurl.a",
       native/"libssl.a", native/"libcrypto.a", "-framework", "SystemConfiguration", "-framework", "Security",
       "-framework", "CoreGraphics", "-framework", "ImageIO", "-lsqlite3", "-lxml2", "-liconv", "-lz",
       "-o", binary]
subprocess.run(cmd, cwd=out, check=True)
imports = subprocess.check_output([tool/"nm", "-gu", binary])
assert b"SecItem" not in imports and b"SecKeychain" not in imports
with tempfile.TemporaryDirectory(dir=out/"tmp") as directory:
    subprocess.run([binary], cwd=directory, timeout=15, check=True)
