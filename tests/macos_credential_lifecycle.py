"""在无界面进程内链接真实桌面服务与 Swift 凭据路径，只替换 macOS 钥匙串边界。"""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("sdk", type=Path)
parser.add_argument("out", type=Path)
parser.add_argument("--source", type=Path,
                    default=root / "dunlin-copilot/macos/Sources/DunlinApp")
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=False)


def read(name):
    path = args.source / name
    source = path.read_bytes()
    print(name, hashlib.sha256(source).hexdigest(), flush=True)
    return source.decode()


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


models = read("Providers/Models.swift")
registry = read("Settings/ConfigRegistryStore.swift")
plan = read("Providers/PlanAccountView.swift")
credentials = read("Platform/CredentialAndCallbacks.swift")
main = out / "main.swift"
# 只需模型的真实连接属性与引用算法，跳过依赖其它界面组件的预算显示。
main.write_text(
    "import Foundation\nimport Security\n"
    "final class LAContext: NSObject { var interactionNotAllowed = false }\n"
    + section(models, "struct ModelProfile:", "  var contextLimit: Int?") + "}\n"
    + section(models, "struct WorkspaceReply<", "struct DesktopIdentity:")
    + section(registry, "struct TurnCredentialRoute:", "struct ConfigRegistry:")
    + section(plan, "struct PlanAccountState:", "final class PlanAccountStore:")
    + section(credentials, "enum ModelCredentialError:", "func deleteProviderCredential(")
    + (root / "tests/macos_credential_lifecycle.swift").read_text())
bridge = out / "bridge.h"
bridge.write_text('#include "dunlin/knowledge.h"\n#include "dunlin/account_credentials.h"\n')
binary = out / "credential-lifecycle"
subprocess.run(["swiftc", "-swift-version", "5", "-O", "-warnings-as-errors",
                "-import-objc-header", str(bridge), "-Xcc", "-I" + str(root / "include"),
                str(main), str(args.sdk.resolve(strict=True)), "-o", str(binary)], check=True)
# 测试可使用安全框架状态码，禁止导入凭据操作或创建真实的认证上下文。
imports = subprocess.check_output(["nm", "-gu", binary])
assert not any(s in imports for s in [b"_SecItem", b"_SecKeychain", b"_SecTask", b"LAContext"])
print("binary", hashlib.sha256(binary.read_bytes()).hexdigest(), flush=True)
with tempfile.TemporaryDirectory(prefix="credential-test-", dir=out) as temp:
    for phase in ["create", "reopen"]:
        result = subprocess.run([str(binary), temp, phase])
        if result.returncode:
            raise SystemExit(result.returncode)
