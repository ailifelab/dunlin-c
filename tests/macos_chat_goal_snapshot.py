"""用内存 SQLite、真实 C 目标请求和客户端 Swift 代码复验读写视图。"""
import argparse
import os
from pathlib import Path
import subprocess
from macos_language_support import language_bridge, SIMPLIFIED

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("stage", type=Path)
parser.add_argument("--json-c", default="/opt/homebrew/opt/json-c", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
stage = args.stage.resolve()
stage.mkdir(mode=0o700, parents=True, exist_ok=False)
for sub in ("home", "tmp", "modules"):
    (stage / sub).mkdir(mode=0o700)
env = dict(os.environ, HOME=str(stage / "home"), CFFIXED_USER_HOME=str(stage / "home"),
           TMPDIR=str(stage / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(stage / "modules"))


def run(command, **kwargs):
    print("+", *command, flush=True)
    return subprocess.run(command, env=env, cwd=root, timeout=120, check=True, **kwargs)


run(["xcrun", "clang", "-std=c11", "-Wall", "-Wextra", "-Iinclude", "-Idesktop",
     "-I" + str(args.json_c / "include"), "tests/macos_chat_goal_snapshot.c",
     "desktop/goal.c", "modules/agent_goal/goal.c", "dunlin-compact/plugins/text.c",
     "-Wl,-dead_strip", "-L" + str(args.json_c / "lib"),
     "-ljson-c", "-lsqlite3", "-o", str(stage / "goal-c")])
responses = run([str(stage / "goal-c")], capture_output=True).stdout
(stage / "responses.jsonl").write_bytes(responses)
chat = (root / "dunlin-copilot/macos/Sources/DunlinApp/Chat/ChatGoalView.swift").read_text()
models = chat[chat.index("struct GoalComposerRequest:"):chat.index("extension WorkspaceStore")]
refresh = chat[chat.index("  private func refresh() {"):chat.rindex("\n}")]
admission = chat[chat.index("  private var canCreate:"):chat.index("  private var proposedObjective:")]
host = r"""
private struct WorkspaceReply<T: Decodable>: Decodable {
    let ok: Bool
    let data: T?
}
// 面板逻辑使用真实刷新方法，窗口和消息循环由可控的读取回调替代。
@propertyWrapper private final class Cell<Value> {
    var wrappedValue: Value
    init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}
private final class Reader {
    var selected: String? = "chat"
    var identityEpoch: Int64 = 7
    var chatStreamRunID: UUID?
    var replies: [(String, (Data) -> Void)] = []
    func readLocalView<T: Decodable>(_ body: [String: String], as type: T.Type,
                                   completion: @escaping (WorkspaceReply<T>) -> Void) {
        enqueue(body, as: type, owner: false, completion: completion)
    }
    func workspaceRequest<T: Decodable>(_ body: [String: String], as type: T.Type,
                                       completion: @escaping (WorkspaceReply<T>) -> Void) {
        enqueue(body, as: type, owner: true, completion: completion)
    }
    private func enqueue<T: Decodable>(_ body: [String: String], as type: T.Type, owner: Bool,
                                       completion: @escaping (WorkspaceReply<T>) -> Void) {
        precondition(body["chat"] == "chat")
        replies.append(((owner ? "owner " : "local ") + body["op"]!, { bytes in
            let value = try? JSONDecoder().decode(WorkspaceReply<T>.self, from: bytes)
            completion(value ?? WorkspaceReply(ok: false, data: nil))
        }))
    }
}
private struct Panel {
    let store = Reader()
    let chat = "chat"
    @Cell var goal: ChatGoal? = nil
    @Cell var latest: ChatGoalRound? = nil
    @Cell var message: String? = nil
    @Cell var loading = true
    @Cell var requestID = UUID()
    @Cell var readFailed = false
    var mayCreate: Bool { canCreate }
    func open() { refresh() }
    FILTER
    REFRESH
}
@main enum GoalReadCheck {
    static func main() throws {
        let lines = String(decoding: FileHandle.standardInput.readDataToEndOfFile(), as: UTF8.self).split(separator: "\n")
        precondition(lines.count == 9)
        var failures = 0
        func check(_ ok: Bool, _ note: String) {
            print(ok ? "PASS" : "FAIL", note)
            if !ok { failures += 1 }
        }
        for (index, text) in lines.enumerated() {
            do {
                let row = try JSONDecoder().decode(WorkspaceReply<ChatGoal>.self, from: Data(text.utf8))
                precondition(row.ok)
                guard let goal = row.data else {
                    check(index == 0, "仅没有目标时返回空数据")
                    continue
                }
                let ownerCanPause = [1, 3, 6].contains(index)
                let ownerCanResume = index == 4
                let expected = ["", "active", "active", "active", "paused", "paused", "active", "complete", "complete"]
                check(goal.phase == expected[index] && goal.objective == "合成目标" &&
                      goal.canPause == ownerCanPause && goal.canResume == ownerCanResume,
                      "目标状态与允许的面板动作 \(index) · \(goal.status)")
                if index == 2 {
                    check(goal.status != "等待恢复" && goal.status != "续跑已启用", "快照无法推断开关")
                }
            } catch {
                print("FAIL C 响应解码", index, error)
                failures += 1
            }
        }
        check(GoalComposerRequest.objective(in: " /goal  保留原文 ") == "保留原文" &&
              GoalComposerRequest.objective(in: "/goal") == "" &&
              GoalComposerRequest.objective(in: "/goals other") == nil, "目标命令与普通文本")
        func acceptsResume(_ submitted: String?, _ objective: String = "") -> Bool {
            GoalComposerRequest(chat: "chat", epoch: 7, objective: objective,
                                submittedDraft: submitted).isResumeCommand
        }
        check(acceptsResume("/goal") && acceptsResume(" \t/goal\n") &&
              !acceptsResume(nil) && !acceptsResume("") && !acceptsResume("/goals") &&
              !acceptsResume("保留输入") && !acceptsResume("/goal 待写内容") &&
              !acceptsResume("/goal 待写内容", "待写内容"),
              "恢复已有目标仅消费本次提交的空参数命令，保留其他草稿")
        let panel = Panel()
        func reply(_ expected: String, _ data: Data, at index: Int = 0) {
            let (route, accept) = panel.store.replies.remove(at: index)
            check(route == expected, "读取路径 " + expected)
            accept(data)
        }
        let noRounds = Data(#"{"ok":true,"data":[]}"#.utf8)
        panel.open()
        reply("owner goal.get", Data(lines[0].utf8))
        check(panel.mayCreate && panel.goal == nil, "空目标允许创建")
        panel.open()
        reply("owner goal.get", Data(#"{"ok":false}"#.utf8))
        check(!panel.mayCreate && !panel.loading, "读取失败不得显示为可新建")
        panel.store.chatStreamRunID = UUID()
        panel.open()
        reply("local goal.get", Data(lines[2].utf8))
        check(panel.goal?.objective == "合成目标" && panel.goal?.canResume == false, "运行中只读查看")
        reply("local goal.rounds", noRounds)
        panel.open()
        panel.store.chatStreamRunID = nil
        panel.open()
        reply("owner goal.get", Data(lines[4].utf8), at: 1)
        reply("local goal.get", Data(lines[2].utf8))
        check(panel.goal?.canResume == true && panel.goal?.revision == 2, "停止后重读，旧快照不能覆盖暂停状态")
        reply("local goal.rounds", noRounds)
        panel.open()
        reply("owner goal.get", Data(lines[6].utf8))
        check(panel.goal?.canPause == true && panel.goal?.revision == 3, "恢复后允许再次暂停")
        reply("local goal.rounds", noRounds)
        panel.open()
        panel.store.identityEpoch += 1
        reply("owner goal.get", Data(lines[4].utf8))
        check(panel.goal?.revision == 3 && panel.store.replies.isEmpty, "旧身份回调不能修改当前显示或继续查询")
        if failures > 0 { exit(1) }
    }
}
"""
swift = stage / "GoalRead.swift"
swift.write_text("import Foundation\n" + models + host.replace("FILTER", admission).replace("REFRESH", refresh))
run(["xcrun", "swiftc", "-parse-as-library", "-swift-version", "5", "-j", "1",
     "-target", "arm64-apple-macos26.0", "-module-cache-path", str(stage / "modules"),
     *map(str, language_bridge(stage, env)), str(swift), "-o", str(stage / "goal-swift")])
raise SystemExit(subprocess.run([str(stage / "goal-swift"), *SIMPLIFIED], input=responses, env=env, timeout=10).returncode)
