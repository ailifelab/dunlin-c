"""只在 Q23 私有目录编译 Swift 宿主，记录生产源码切片及编译输入。"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys

repo = Path(__file__).resolve().parents[2]
src = repo / "dunlin-copilot/macos/Sources"
app = src / "DunlinApp"
suite = Path(__file__).resolve().parent
work = repo / ".tmp/q23-permissions"
lead = repo / "reports/q23/lead"
lib = Path(os.environ["LIB"])
sys.path.insert(0, str(suite))
from binaries import verify
verify(Path(os.environ["CLI"]), lib)
assert repo == Path.cwd() and sys.platform == "darwin" and __debug__
assert Path(os.environ["HOME"]).resolve().is_relative_to(work)
assert sys.argv[1].isalnum()
out = work / sys.argv[1]
out.mkdir(mode=0o700)
overlays = []
if len(sys.argv) > 2:
    # 仅供统一重建前验证自有变更。直接测随包动态库时不带第二个标签。
    assert len(sys.argv) == 3 and sys.argv[2].isalnum()
    overlays = [work / sys.argv[2] / "libfix.dylib"]
os.umask(0o077)
store = app / "Workspace/WorkspaceStore.swift"
grant = app / "Agent/GrantStore.swift"
models = app / "Providers/Models.swift"
batch = app / "Agent/ApplicationGrantBatchView.swift"
panel = app / "Agent/ToolApprovalPanel.swift"
callback = app / "Platform/CredentialAndCallbacks.swift"
images = app / "Agent/DockerImageChecklist.swift"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def identify(p):
    print(sha(p.read_bytes()), p.relative_to(repo) if p.is_relative_to(repo) else p, flush=True)


def extract(path, start, end):
    source = path.read_text()
    a = source.index(start)
    b = source.index(end, a)
    snippet = source[a:b]
    print("SOURCE", path.name, source.count("\n", 0, a) + 1, source.count("\n", 0, b) + 1,
          sha(snippet.encode()), start, flush=True)
    return snippet


def build():
    swift = Path(os.environ["DEVELOPER_DIR"]) / "Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
    body = (suite / "Host.swift").read_text()
    for path in [Path(__file__), panel, store, grant, models, batch, callback, images, suite / "Host.swift", lib]:
        identify(path)
    snippets = {
        "提取审批回调": extract(store, "    box.approve = { [weak box]", "    let runProject ="),
        "提取授权审计": extract(store, "      var auditProvider = dc_approval_audit_provider", "      guard let control ="),
        "提取项目判断": extract(store, "    let projectTurn = runRow.map", "    let autoInbox ="),
        "提取工具选项": extract(store, '      settings["desktop_tools"] = selfRunTools', "      if autoInbox {"),
        "提取执行器": extract(store, "  func chatGrantCancellationOwners()", "  func stopSelectedChat()"),
        "提取审批逻辑": extract(store, "  private func reviewTool(", "  func revokeTemporaryPaths()"),
        "提取审批界面": extract(store, "  private func toolReviewAlert(", "  func renameChat("),
        "提取持久终端": extract(store, "  var selectedPersistentBashPreference:", "  private var selectedChatReadyToSend:"),
        "提取聊天取消": extract(store, "  func cancel() {\n    callbacks.cancel()", "\n}\n\nprivate struct ChatRunIssue"),
    }
    for label, segment in snippets.items():
        marker = "// " + label
        assert body.count(marker) == 1
        body = body.replace(marker, segment)
    host = out / "PermissionHost.swift"
    host.write_text("\n".join([
        "import Foundation", "import CDesktop", "import AppKit", "import SwiftUI",
        panel.read_text(),
        extract(models, "struct GrantRecord:", "struct SkillResource:"),
        extract(store, "final class NativeStoreReference:", "struct GoalContinuation:"),
        extract(store, "struct PersistentBashPreference:", "struct LivePermissionSelection"),
        extract(callback, "final class NativeApproval:", "enum ModelCredentialError:"),
        extract(images, "struct LocalDockerImage:", "@MainActor final class DockerImageQuestion:"),
        extract(grant, "extension WorkspaceStore {", "struct GrantSettings:"),
        extract(grant, "struct ToolGrantReceipt:", "extension View {"),
        extract(grant, "struct PlatformGrant:", "private struct RevocationHistory:"),
        extract(grant, "private struct RemoteAccountSecret:", "struct PlatformGrantList:"),
        extract(batch, "extension WorkspaceStore {", "struct ApplicationGrantBatchView:"),
        body,
    ]))
    sources = [host, app / "Agent/GrantCancellation.swift", app / "Agent/ApprovalArgumentsView.swift",
               app / "Agent/ApplicationGrantBatch.swift"]
    for source in [*sources, *overlays]:
        identify(source)
    command = [swift, "-swift-version", "5", "-target", "arm64-apple-macos26.0", "-parse-as-library",
               "-module-cache-path", work / "cache", "-I", src / "CDesktop", "-Xcc", "-Iinclude",
               "-Xcc", "-Ibuild/native-deps/macos26/include", *sources, *overlays, lib,
               "-Xlinker", "-rpath", "-Xlinker", lib.parent, "-o", out / "probe"]
    print("COMMAND", *command, flush=True)
    subprocess.run(command, check=True, timeout=130)
    identify(out / "probe")


build()
