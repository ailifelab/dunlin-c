"""隔离运行设置控制器的通知和编辑逻辑，不弹窗或读取凭据。"""
from pathlib import Path
import argparse
import os
import subprocess
from macos_language_support import SIMPLIFIED, language_bridge, static_labels

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("stage", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
settings = root / "dunlin-copilot/macos/Sources/DunlinApp/Settings"
stage = args.stage.resolve()
stage.mkdir(mode=0o700, parents=True, exist_ok=False)
for sub in ("home", "tmp", "modules"):
    (stage / sub).mkdir(mode=0o700)
env = dict(os.environ, HOME=str(stage / "home"), CFFIXED_USER_HOME=str(stage / "home"),
           TMPDIR=str(stage / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(stage / "modules"))
general = (settings / "GeneralSettingsView.swift").read_text()
permission_row = static_labels(general).split('settingsRow("当前默认权限"', 1)[1].split('Button("恢复为请求批准")', 1)[0]
picker = (settings.parent / "Agent/PermissionModePicker.swift").read_text().split("private struct PlanModeSelection:")[0]
# 菜单和悬浮提示共用同一组实际文案。恢复时只保留单聊的显式选择。
assert "恢复默认值不会更改已有聊天" not in permission_row and "仅影响本次运行" not in static_labels(picker)
assert all(word in permission_row for word in ("当前身份", "未单独设置", "已单独保存", "运行中", "下一回合"))
assert "Text(scopeHint)" in picker and "Text(defaultHint)" in picker and ".help(scopeHint + defaultHint)" in picker
permission_hints = picker[picker.index("    let scopeHint ="):picker.index("    Menu {")]
notifications = general[general.index("  func refreshNotificationStatus()"):general.index("  func notifyCompletion(")]
context = (settings / "ContextSettingsView.swift").read_text()
limits = context[context.index("enum ContextThreshold {"):context.index("struct ContextStrategyInventory")]
remote = (settings / "RemoteHostsSettingsView.swift").read_text()
hosts = remote[remote.index("private struct RegisteredRemoteHost:"):remote.index("struct RemoteHostsSettingsView:")]
data = (settings / "DataSettingsView.swift").read_text()
records = data[data.index("struct FileHistoryStatus:"):data.index("struct DataSettingsView:")]
maintenance = data[data.index("  private func reload()", data.index("private struct DataMaintenanceView:")):
                   data.index("enum TranscriptFormat:")]
source = r'''
import Foundation

// 只重排内存中的读写回执，绝不访问文件或执行真实清理。
struct ResultRow<T> {
    let ok: Bool
    let data: T?
    let error: String?
}
@MainActor final class MaintenanceStore {
    var busy = false
    var identityEpoch: Int64 = 1
    var replies: [String: [(Any?) -> Void]] = [:]
    func readLocalView<T>(_ body: [String:String], as: T.Type, completion: @escaping (ResultRow<T>) -> Void) {
        replies[body["op"]!, default: []].append { value in
            completion(ResultRow(ok: value != nil, data: value as? T, error: value == nil ? "failed" : nil))
        }
    }
    func workspaceRequest<T>(_ body: [String:String], as: T.Type, completion: @escaping (ResultRow<T>) -> Void) {
        readLocalView(body, as: T.self, completion: completion)
    }
}
@propertyWrapper final class State<T> {
    var wrappedValue: T
    init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}
@MainActor struct Maintenance {
    let store: MaintenanceStore
    @State var status: FileHistoryStatus? = nil
    @State var migration: WorkspaceMigration? = nil
    @State var pending: [PendingFileStage] = []
    @State var error = ""
    @State var working = false
    @State var requestID = UUID()
    func fileHistoryError(_ error: String?) -> String { error ?? "未知" }
    func start() { reload() }
    func clean() { cleanup() }
    MAINTENANCE

// 仅控制系统回执先后次序，通知状态和保存条件取自生产代码。
final class UNUserNotificationCenter {
    enum Option { case alert, sound }
    enum Status { case denied, authorized, notDetermined }
    struct Receipt { let authorizationStatus: Status }
    static let instance = UNUserNotificationCenter()
    static func current() -> UNUserNotificationCenter { instance }
    var queries: [(Receipt) -> Void] = []
    var requests: [(Bool, Error?) -> Void] = []
    func getNotificationSettings(_ complete: @escaping (Receipt) -> Void) { queries.append(complete) }
    func requestAuthorization(options: [Option], completion: @escaping (Bool, Error?) -> Void) {
        requests.append(completion)
    }
}
@MainActor final class WorkspaceStore {
    var identityEpoch: Int64 = 1
    var notificationRequestID = UUID()
    var notificationStatusKey = ""
    var notificationPending = false
    var generalPreferences = GeneralPreferences()
    var saved = 0
    func saveSettings() { saved += 1 }
    NOTIFICATIONS
}
@main enum SettingsChecks {
    @MainActor static func settle() async {
        await withCheckedContinuation { continuation in
            DispatchQueue.main.async { continuation.resume() }
        }
    }
    @MainActor static func main() async throws {
        var failures = 0
        func check(_ value: Bool, _ name: String) {
            print(value ? "PASS" : "FAIL", name)
            if !value { failures += 1 }
        }
        func hint(live: String?, futureOnly: Bool) -> String {
            PERMISSION_HINTS
            return scopeHint + defaultHint
        }
        let idle = hint(live: nil, futureOnly: false)
        let live = hint(live: "agent", futureOnly: false)
        let next = hint(live: nil, futureOnly: true)
        check(idle.contains("单独保存到本聊天") && live.contains("下一项操作") && live.contains("待审批") &&
              next.contains("下次发送") && next.contains("当前回合") && next.contains("恢复审批"),
              "区分空闲单聊、运行中尚未判断的操作和下一回合")
        check([idle, live, next].allSatisfy { $0.contains("更新当前身份的默认权限") && $0.contains("未单独设置") },
              "三种状态都提示修改身份默认权限的影响范围")
        let system = UNUserNotificationCenter.current()
        let store = WorkspaceStore()
        check([0.25, 0.8, 0.95, 1.25, -1, .greatestFiniteMagnitude, -.greatestFiniteMagnitude, .nan]
            .map(ContextThreshold.percent) == [25, 80, 95, 95, 25, 95, 25, 80],
            "阈值换算覆盖边界、超大有限值和无效偏好")
        store.refreshNotificationStatus()
        store.setCompletionNotifications(true)
        store.refreshNotificationStatus()
        check(system.queries.count == 1 && system.requests.count == 1,
              "正在申请系统权限时重新进入设置不替换进行中的请求")
        system.requests.removeFirst()(true, nil)
        await settle()
        system.queries.removeFirst()(.init(authorizationStatus: .notDetermined))
        await settle()
        check(store.generalPreferences.notifyOnCompletion && !store.notificationPending &&
              store.notificationStatusKey.isEmpty && store.saved == 1, "过期查询不得把已获准的通知标成首次开启")
        store.setCompletionNotifications(true)
        store.setCompletionNotifications(false)
        system.requests.removeFirst()(true, nil)
        await settle()
        check(!store.generalPreferences.notifyOnCompletion && !store.notificationPending && store.saved == 2,
              "关闭后忽略迟到的允许回执")
        store.refreshNotificationStatus()
        store.refreshNotificationStatus()
        system.queries.removeLast()(.init(authorizationStatus: .authorized))
        system.queries.removeFirst()(.init(authorizationStatus: .denied))
        await settle()
        check(store.notificationStatusKey.isEmpty, "新查询先返回时屏蔽旧的拒绝状态")
        store.setCompletionNotifications(true)
        system.requests.removeFirst()(false, nil)
        await settle()
        check(!store.notificationStatusKey.isEmpty && !appText(store.notificationStatusKey).isEmpty && !store.generalPreferences.notifyOnCompletion &&
              !store.notificationPending, "系统拒绝后明确提示且保持关闭")
        let saved = store.saved
        store.setCompletionNotifications(true)
        store.identityEpoch += 1
        store.notificationStatusKey = "另一身份"
        store.notificationPending = false
        system.requests.removeFirst()(true, nil)
        await settle()
        check(store.notificationStatusKey == "另一身份" && !store.generalPreferences.notifyOnCompletion &&
              store.saved == saved, "身份变化后不写入旧的允许回执")
        let rows = (0..<17).map { index in
            RegisteredRemoteHost(name: "owned-\(index)", host: "fixture.invalid", port: 2222,
              user: "fixture", identity: "/nonexistent/key", known_hosts: "/nonexistent/hosts",
              revision: Int64(index + 1))
        }
        var catalog = RemoteHostCatalog()
        catalog.replace(rows, focus: nil)
        check(catalog.page == 0 && catalog.visible.count == 8 && catalog.lastPage == 2, "分页首页与上界")
        catalog.show(1)
        check(catalog.visible.map(\.name) == Array(rows[8..<16].map(\.name)), "下一页保持顺序且不漏项")
        catalog.replace(rows, focus: rows[16].name)
        check(catalog.page == 2 && catalog.visible.first?.name == rows[16].name, "新增后定位登记所在页")
        var draft = RemoteHostDraft(rows[16], epoch: 7)
        draft.host = "unsaved.invalid"
        catalog.replace(Array(rows.dropFirst()), focus: nil)
        check(catalog.page == 1 && catalog.visible.count == 8 && draft.host == "unsaved.invalid" &&
              draft.name == rows[16].name && rows[16].host == "fixture.invalid",
              "移除另一项后回到有效页，列表与编辑草稿互不覆盖")
        catalog.replace([], focus: nil)
        check(catalog.page == 0 && catalog.visible.isEmpty, "清空后没有空白尾页")
        let edit = draft.saveRequest(for: 7)
        let fields = edit?["host"] as? [String: Any]
        check(edit?["expectedRevision"] as? Int64 == 17 && fields?.count == 6 &&
              fields?["host"] as? String == "unsaved.invalid" && fields?["port"] as? Int == 2222 &&
              fields?["identity"] as? String == rows[16].identity &&
              fields?["known_hosts"] as? String == rows[16].known_hosts && draft.saveRequest(for: 8) == nil,
              "编辑保留版本、端口和路径，跨身份不发送")
        var fresh = RemoteHostDraft(epoch: 7)
        check(fresh.port == "22" && fresh.revision == 0 && fresh.saveRequest(for: 7) == nil,
              "新建不沿用编辑状态，空表单不提交")
        fresh.name = "owned"
        fresh.host = "fixture.invalid"
        fresh.user = "fixture"
        fresh.identity = "/nonexistent/key"
        fresh.knownHosts = "/nonexistent/hosts"
        let create = fresh.saveRequest(for: 7)!
        check(create["op"] as? String == "remote_hosts.save" && create["expectedRevision"] as? Int64 == 0,
              "新建以零版本保存")
        try JSONSerialization.data(withJSONObject: create).write(
            to: URL(fileURLWithPath: CommandLine.arguments[1]), options: .withoutOverwriting)
        for (key, invalid) in [(\RemoteHostDraft.name, "-bad"), (\.name, String(repeating: "a", count: 65)),
                               (\.host, "user@host"), (\.identity, "~/key"), (\.knownHosts, "relative/path"),
                               (\.port, "0"), (\.port, "65536"), (\.port, "not a number")] {
            var bad = fresh
            bad[keyPath: key] = invalid
            check(bad.saveRequest(for: 7) == nil && bad.validationIssue != nil, "拒绝无效的主机登记字段")
        }
        check(remoteHostIssue("remote host changed; reload before saving").contains("刷新"),
              "版本冲突提供重新编辑提示")
        let db = MaintenanceStore()
        let panel = Maintenance(store: db)
        let current = FileHistoryStatus(operations: 1, blobBytes: 0, pendingStages: 0, cleaned: 1)
        let previous = FileHistoryStatus(operations: 1, blobBytes: 0, pendingStages: 1, cleaned: 0)
        panel.start()
        panel.clean()
        panel.clean()
        check(db.replies["receipts.cleanup"]?.count == 1, "清理期间重复操作只提交一次")
        db.replies["receipts.cleanup"]!.removeFirst()(current)
        db.replies["receipts.status"]!.removeLast()(current)
        db.replies["receipts.pending"]!.removeLast()([PendingFileStage]())
        db.replies["receipts.status"]!.removeFirst()(previous)
        db.replies["receipts.pending"]!.removeFirst()([PendingFileStage(id: "old", root: "/", path: "fake", created: 0)])
        check(panel.status?.pendingStages == 0 && panel.pending.isEmpty && !panel.working,
              "清理完成后旧查询不得重新显示已清理的项目")
        db.replies["chats.workspace.migration"]!.removeFirst()(nil)
        check(panel.error.isEmpty, "清理前迟到的读取错误不能替换新结果")
        panel.start()
        db.replies["receipts.pending"]!.removeLast()(nil)
        check(!panel.error.isEmpty && panel.pending.isEmpty, "读取待办失败时提供反馈且不显示旧列表")
        db.identityEpoch += 1
        db.replies["receipts.status"]!.removeLast()(previous)
        check(panel.status?.pendingStages == 0, "切换身份后不展示前一份维护结果")
        if failures != 0 { exit(1) }
    }
}
'''
swift = stage / "SettingsCheck.swift"
swift.write_text(limits + hosts + records + source.replace("PERMISSION_HINTS", permission_hints)
                 .replace("NOTIFICATIONS", notifications)
                 .replace("MAINTENANCE", maintenance))
command = ["xcrun", "swiftc", *language_bridge(stage, env), "-swift-version", "5", "-parse-as-library", "-j", "1",
           "-target", "arm64-apple-macos26.0", "-module-cache-path", str(stage / "modules"),
           str(settings / "GeneralPreferences.swift"), str(swift), "-o", str(stage / "settings-check")]
print("+", *command, flush=True)
subprocess.run(command, check=True, env=env, timeout=120)
raise SystemExit(subprocess.run([str(stage / "settings-check"), str(stage / "registration.json"), *SIMPLIFIED],
                                env=env, timeout=20).returncode)
