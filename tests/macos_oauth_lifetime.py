"""Compile production host ownership with socket-owning synthetic account peers."""
from pathlib import Path
import subprocess
import sys

root = Path("dunlin-copilot/macos/Sources/DunlinApp")
source = (root / "Providers/DeepSeekAccountView.swift").read_text()
owner = source[source.index("final class AccountAuthorizationSessions {"):source.index("struct DeepSeekAccountPanel:")]
source = (root / "Workspace/WorkspaceStore.swift").read_text()
start = source.index("  var identityEpoch: Int64 = 0")
end = source.index("\n  }", source.index("  func authorizationSessions()", start)) + 4
# 仅提取身份变更时的账户释放语句，其他界面状态由应用持有。
reset = source.index("        accountAuthorizationSessions = nil", start, end)
property_start = source.index("  private var accountAuthorizationSessions:", reset, end)
host = source[start:source.index("        cancelGoalWake()", start, reset)]
host += source[reset:source.index("\n",reset)] + "\n      }\n    }\n  }\n" + source[property_start:end]
output = Path(sys.argv[1])
swift = output / "lifetime.swift"
swift.write_text(r"""
import Foundation
import Darwin
class SocketPeer {
  let fd: Int32
  var port: UInt16 = 0
  init() {
    fd = socket(AF_INET, SOCK_STREAM, 0)
    var address = sockaddr_in()
    address.sin_family = sa_family_t(AF_INET)
    address.sin_addr.s_addr = inet_addr("127.0.0.1")
    let bound = withUnsafePointer(to: &address) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
        bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
      }
    }
    precondition(bound == 0 && listen(fd, 4) == 0)
    var size = socklen_t(MemoryLayout<sockaddr_in>.size)
    _ = withUnsafeMutablePointer(to: &address) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &size) }
    }
    port = UInt16(bigEndian: address.sin_port)
  }
  deinit { close(fd) }
}
final class DeepSeekAccountStore: SocketPeer {
  init(directory: URL) { super.init() }
}
final class PlanAccountStore: SocketPeer {
  init(directory: URL, kind: String) { super.init() }
}
""" + owner + """
final class Host {
  var directory = URL(fileURLWithPath: "/synthetic/identity-A")
  var commandTemplateError = ""
""" + host + r"""
}
func reachable(_ port: UInt16) -> Bool {
  let fd = socket(AF_INET, SOCK_STREAM, 0)
  defer { close(fd) }
  var address = sockaddr_in()
  address.sin_family = sa_family_t(AF_INET)
  address.sin_addr.s_addr = inet_addr("127.0.0.1")
  address.sin_port = port.bigEndian
  return withUnsafePointer(to: &address) {
    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
      connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) == 0
    }
  }
}
let host = Host()
let ports: [UInt16] = autoreleasepool {
  let panel = host.authorizationSessions()
  return [panel.deepSeek.port, panel.kimi.port, panel.chatGPT.port]
}
precondition(ports.allSatisfy(reachable))
precondition(host.authorizationSessions().deepSeek.port == ports[0])
host.directory = URL(fileURLWithPath: "/synthetic/identity-B")
host.identityEpoch += 1
precondition(ports.allSatisfy { !reachable($0) })
let nextPort = host.authorizationSessions().deepSeek.port
precondition(reachable(nextPort))
print("PASS production host ownership keeps native loopback peers alive after panel release; identity change closes old peers and permits a fresh session.")
""")
binary = output / "lifetime"
subprocess.run(["swiftc", str(swift), "-o", str(binary)], check=True)
subprocess.run([str(binary)], check=True)
