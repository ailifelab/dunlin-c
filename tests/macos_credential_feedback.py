"""独立编译 Store 的真实提示分支，检查被拒、中断和暂时失败的提示。"""
import argparse
import hashlib
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("out", type=Path)
parser.add_argument("--source", type=Path, default=root / "dunlin-copilot/macos/Sources/DunlinApp")
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=False)


def read(name):
    raw = (args.source / name).read_bytes()
    print(name, hashlib.sha256(raw).hexdigest(), flush=True)
    return raw.decode()


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


registry = read("Settings/ConfigRegistryStore.swift")
workspace = read("Workspace/WorkspaceStore.swift")
provider = section(registry, "struct ProviderConnectionTest:", "struct ConfigImportSource:")
probe = section(workspace[workspace.index("  func testConnection("):],
                "        if !result.ok {", "        self.connectionStatus =\n          result.listKnown")
# 取自现有失败兜底，不将模型返回的任意文本解释为凭据错误。
fallback = section(workspace[workspace.index('case "round_paused": issue.message'):],
                   "          default: issue.message", "\n          }")
main = out / "main.swift"
main.write_text("""import Foundation
struct ModelProbe { let ok = false; let httpStatus: Int?; let error: String? }
struct Profile { let authentication: String? }
struct Issue { var message = "" }
""" + provider + """
final class Probe {
  var connectionStatus = ""
  func observe(_ result: ModelProbe, _ p: Profile) {
""" + probe + """
  }
}
func chat(_ result: [String: String], _ p: Profile) -> String {
  var issue = Issue()
  let admittedTurn: Profile? = nil
  _ = admittedTurn
  switch result["status"] {
  case "completed": break
""" + fallback + """
  }
  return issue.message
}
""" + (root / "tests/macos_credential_feedback.swift").read_text())
binary = out / "credential-feedback"
subprocess.run(["swiftc", "-swift-version", "5", "-warnings-as-errors", str(main), "-o", str(binary)], check=True)
print("binary", hashlib.sha256(binary.read_bytes()).hexdigest(), flush=True)
raise SystemExit(subprocess.run([str(binary)]).returncode)
