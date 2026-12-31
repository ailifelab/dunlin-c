"""在隔离数据根循环调用插件健康检查，借用真实 C 回调并在两条队列排空后核对释放。"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]
sources = repo / "dunlin-copilot/macos/Sources"
lib = Path(sys.argv[1]).resolve(strict=True)


def fragment(file, start, until):
    path = sources / "DunlinApp" / file
    code = path.read_text()
    selected = code[code.index(start):code.index(until, code.index(start))]
    print(file, hashlib.sha256(selected.encode()).hexdigest(), flush=True)
    return selected


units = [
    "import Foundation\nimport AppKit\nimport CDesktop",
    fragment("Agent/GrantCancellation.swift", "final class NativeGrantCancellation", "struct GrantCancellationOwner"),
    fragment("Providers/Models.swift", "struct ToolApprovalAudit", "struct StoredGrant"),
    fragment("Agent/ToolApprovalPanel.swift", "struct TurnToolClass", "\n// AppKit can synthesize"),
    fragment("Platform/CredentialAndCallbacks.swift", "final class NativeApproval", "enum ModelCredentialError"),
    """
struct WorkspaceReply<T: Decodable>: Decodable { let ok: Bool; let error: String?; let data: T? }
final class Handle {
  let raw: OpaquePointer = dc_open(CommandLine.arguments[1])!
  deinit { dc_close(raw) }
}
final class Store {
  var identityEpoch = 1, terminating = false
  var handle: Handle? = Handle()
  let queue = DispatchQueue(label: "test.extension.requests")
""",
    fragment("Workspace/WorkspaceStore.swift", "  nonisolated func decode<", "  func reload(refreshMessages:"),
    fragment("Extensions/ExtensionsView.swift", "  func extensionRequest<", "  func beginExtensionHealthWatch("),
    """
}
struct Reference {
  weak var box: Callbacks?
  weak var grant: NativeGrantCancellation?
}
final class Fixture {
  let store = Store()
  var weakRefs = [Reference]()
  var received = 0
  func exercise() {
    for i in 0..<1000 {
      let box = Callbacks()
      weakRefs.append(Reference(box: box, grant: box.grantCancellation))
      let op = i % 2 == 0 ? "extensions.list" : "extensions.faults"
      store.extensionRequest(["op": op], as: [String].self, cancel: box) { reply in
        precondition(reply.ok && reply.data?.isEmpty == true)
        self.received += 1
      }
    }
    // 保证最后一次回调已离开工作队列，主队列也已完成之前投递的全部结果。
    store.queue.async {
      DispatchQueue.main.async {
        let boxes = self.weakRefs.filter { $0.box != nil }.count
        let controls = self.weakRefs.filter { $0.grant != nil }.count
        print("finished", self.received, "callbacks alive", boxes, "grant controls alive", controls)
        self.store.handle = nil
        exit(self.received == 1000 && boxes == 0 && controls == 0 ? 0 : 1)
      }
    }
  }
}
@main struct Main {
  static func main() {
    DispatchQueue.main.async { Fixture().exercise() }
    dispatchMain()
  }
}
""",
]

with tempfile.TemporaryDirectory(prefix="macos-plugin-lifetime-") as folder:
    work = Path(folder)
    for name in ("home", "tmp", "state", "config", "data"):
        (work / name).mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(work / "home"), CFFIXED_USER_HOME=str(work / "home"),
               TMPDIR=str(work / "tmp"), XDG_CONFIG_HOME=str(work / "config"),
               XDG_DATA_HOME=str(work / "data"), CLANG_MODULE_CACHE_PATH=str(work / "modules"))
    program = work / "Test"
    swift = work / "Test.swift"
    swift.write_text("\n".join(units))
    subprocess.run(["swiftc", "-swift-version", "5", "-parse-as-library", "-O", "-j", "1",
                    "-module-cache-path", str(work / "modules"), "-I", str(sources / "CDesktop"),
                    "-Xcc", "-I" + str(repo / "include"), str(swift), str(lib), "-o", str(program)],
                   env=env, cwd=work, check=True, timeout=240)
    subprocess.run([str(program), str(work / "state")], env=env, cwd=work, check=True, timeout=150)
