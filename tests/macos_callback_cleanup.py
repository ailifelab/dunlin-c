"""离屏编译原生回调、退出和审批收尾，合成进度及外部取消，不启动应用。"""
from pathlib import Path
import hashlib
import os
import subprocess
import sys
import tempfile

if len(sys.argv) != 2:
    raise SystemExit("usage: macos_callback_cleanup.py PATH_TO_TEST_DYLIB")
lib = Path(sys.argv[1]).resolve(strict=True)
tests = Path(__file__).resolve().parent
repo = tests.parent
sources = repo / "dunlin-copilot/macos/Sources"
app = sources / "DunlinApp"


def read(name):
    return (app / (name + ".swift")).read_text()


def part(code, start, end):
    begin = code.index(start)
    return code[begin:code.index(end, begin)]


store = read("Workspace/WorkspaceStore")
panel = read("Agent/ToolApprovalPanel")
agent = read("Agent/AgentCollaborationView")
ext = read("Extensions/ExtensionsView")
models = read("Providers/Models")
pieces = {
    "公共类型": "\n".join([
        part(read("Agent/GrantCancellation"), "final class NativeGrantCancellation", "struct GrantCancellationOwner"),
        part(models, "struct ToolApprovalAudit", "struct StoredGrant"),
        part(models, "struct GrantRecord:", "struct ToolGrantOrigin:"),
        part(panel, "struct TurnToolClass", "\n// AppKit can synthesize"),
        part(read("Platform/CredentialAndCallbacks"), "final class NativeApproval", "enum ModelCredentialError"),
        part(read("Extensions/ExtensionCommandSheet"), "indirect enum JSONValue", "struct ExtensionCommandSelection"),
        part(store, "final class NativeStoreReference", "final class NativeIdentityReference"),
        part(store, "@MainActor private final class ChatRun", "private struct ChatRunIssue"),
        read("Chat/ChatStreamCursor"),
        part(agent, "final class AgentApprovalRequest:", "extension WorkspaceStore {"),
    ]),
    "面板收尾": "\n".join([
        part(panel, "  private var completion:((NSApplication.ModalResponse)", "  override init()"),
        part(panel, "  func cancel() { finish(.abort) }", "  func showPendingRequest()"),
        part(panel, "  private func finish(_ result:NSApplication.ModalResponse)", "    prepareContent()"),
    ]),
    "退出状态": part(store, "  @Published private(set) var quittingChats", "  @Published private var launchRestarts") +
              part(store, "  @Published var terminating", "  var nativeAgentReading"),
    "扩展请求": "\n".join([
        part(store, "  nonisolated func decode<", "  func reload(refreshMessages:"),
        part(ext, "  func preparePluginTermination(", "  func resumePluginHealthAfterQuitFailure("),
        part(ext, "  func extensionRequest<", "  func beginExtensionHealthWatch("),
    ]),
    "暂停按钮": part(ext, 'Button(downloadPaused ? "继续下载" : "暂停") {',
                   '}.accessibilityIdentifier("compat.download.pause")').split("{", 1)[1],
    "回合收尾": "\n".join([
        part(store, "  var mcpReviewAlert:", "  var directory: URL"),
        part(store, "  private func endChatRun(", "  private func restoreUnsentDraft("),
        part(store, "  private func presentChatReview(", "  private func reviewPlan("),
        part(store, "  func stop() {", "\n  }\n") + "\n  }",
    ]),
    "外部轮询": part(read("Extensions/InboundMCPHost"), "    if let active {", "    if let pending {"),
    "工具审批完成": part(store, "    willPresent()\n    presentChatReview(alert, run: run) { [self] result in\n      var allowed", "\n  }\n"),
    "工具等待": part(store, "    let box = run.callbacks\n    box.externalCancelled", "    box.event =") +
             part(store, "    box.approve = { [weak box] tool", "    let context = Unmanaged.passUnretained(box)"),
    "协作等待": part(agent, "    box.approve = {tool,args in", "    let ptcOnly = generalPreferences"),
    "协作返回": part(agent, "        let outcome=status,message=detail", "\n      }\n"),
    "协作收尾": part(agent, "  private func finishAgentWorker(", "  private func agentApprovalArguments("),
    "取出待审项": part(agent, "  private func presentAgentApproval() {", "      guard let window=NSApp.keyWindow"),
}
code = Path(__file__).with_suffix(".swift").read_text()
for label, segment in pieces.items():
    marker = "// 注入" + label
    assert code.count(marker) == 1 and segment.strip(), label
    code = code.replace(marker, segment)
print("Swift", hashlib.sha256(code.encode()).hexdigest(), "C", hashlib.sha256(lib.read_bytes()).hexdigest(), flush=True)

with tempfile.TemporaryDirectory(prefix="macos-callback-cleanup-") as directory:
    tmp = Path(directory)
    for name in ("home", "tmp", "config", "cache", "data"):
        (tmp / name).mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(tmp/"home"), CFFIXED_USER_HOME=str(tmp/"home"),
               TMPDIR=str(tmp/"tmp"), XDG_CONFIG_HOME=str(tmp/"config"), XDG_CACHE_HOME=str(tmp/"cache"),
               XDG_DATA_HOME=str(tmp/"data"), CLANG_MODULE_CACHE_PATH=str(tmp/"modules"))
    swift, exe = tmp/"Cleanup.swift", tmp/"Cleanup"
    swift.write_text(code)
    subprocess.run(["swiftc", "-swift-version", "5", "-parse-as-library", "-O", "-j", "1",
                    "-module-cache-path", str(tmp/"modules"), "-I", str(sources/"CDesktop"),
                    "-Xcc", "-I"+str(repo/"include"), str(swift), str(lib), "-o", str(exe)],
                   env=env, cwd=tmp, check=True, timeout=240)
    failed = []
    for mode in ("normal", "resumed", "paused", "chat-quit", "worker-first", "tick-first", "pending", "replacement"):
        data = tmp/mode
        data.mkdir(mode=0o700)
        try:
            result = subprocess.run([str(exe), mode, str(data)], env=env, cwd=tmp, timeout=12)
            if result.returncode != 0:
                failed.append((mode, result.returncode))
        except subprocess.TimeoutExpired:
            failed.append((mode, "timeout"))
    if failed:
        raise SystemExit(f"FAIL {failed}")
