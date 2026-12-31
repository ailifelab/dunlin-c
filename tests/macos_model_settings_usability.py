"""离屏检查设置页可见说明、禁用边界和网页搜索回执，不启动 App 或读钥匙串。"""
from pathlib import Path
import os
import subprocess
import sys

from macos_language_support import SIMPLIFIED, language_bridge, static_labels

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
settings = (app / "Settings/SettingsView.swift").read_text()
web = (app / "Settings/WebSearchSettingsView.swift").read_text()
appearance = (app / "App/AppearanceStore.swift").read_text().split("struct AppearanceSettingsView:", 1)[1]
workspace = (app / "Workspace/WorkspaceStore.swift").read_text()
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)


def between(source, begin, end):
    pos = source.index(begin)
    return source[pos:source.index(end, pos)]


# 用同一批检查记录改动前后可见文本和对应入口，悬浮提示不能代替常显说明。
header = between(settings, "@ViewBuilder private var sectionHeader", "  private var savedKey")
checks = [
    ("通用和权限与数据页头常显模式入口与风险边界",
     all(t in static_labels(header) for t in ('currentSection == "通用"', 'currentSection == "权限与数据"',
                               'Text("在聊天输入框旁', '帮我批准', '普通读写', '敏感操作', '新增路径', '禁止'))),
    ("设置禁用原因与禁用判定共用状态，说明在不可用内容之外",
     '.disabled(blockReason != nil)' in settings and 'blockReason ?? configurationNotice' in settings
     and 'settings.editing-unavailable' in settings),
    ("外观待应用与按钮可用性使用相同判定",
     'hasPendingTheme ? "已选，待应用"' in static_labels(appearance) and '.disabled(!hasPendingTheme)' in static_labels(appearance)
     and 'Button("应用所选皮肤") { store.theme = selection }' in static_labels(appearance)),
    ("网页搜索明确本地配置、未验证和仅更换时填写",
     all(t in static_labels(web) for t in ('配置已保存', '未验证', '仅更换', 'web-search.configuration', 'web-search.key'))),
    ("读取中、更新中、读取失败可区分，保留待清理说明",
     all(t in static_labels(web) for t in ('正在读取', '正在更新', '无法读取', '重新读取', 'pending_cleanup', '待从钥匙串清理'))),
    ("网页搜索无额外密钥读取或联网调用",
     web.count('dc_web_search_get_settings(') == web.count('dc_web_search_save_settings(') == 1
     and web.count('dc_web_search_check_credential(') == 1
     and 'dc_web_search_check_credential(' in between(web, 'private func checkCredential(', 'private func refresh(')
     and all(t not in static_labels(web) for t in ('SecItem', 'URLSession', 'vault.load', '已连接', '连接成功', '密钥有效'))),
]
for label, ok in checks:
    print("PASS" if ok else "FAIL", label, flush=True)
if not all(ok for _, ok in checks):
    sys.exit(1)

# 直接编译页面使用的状态判断和异步回调。替身仅模拟队列、元数据和保存状态。
fixture = r'''
import Foundation
import CDesktop

func check(_ passed: Bool, _ description: String) {
    guard passed else { print("FAIL", description); exit(1) }
    print("PASS", description)
}

final class ManualQueue {
    var tasks: [() -> Void] = []
    func async(_ task: @escaping () -> Void) { tasks.append(task) }
    func run(_ index: Int = 0) { tasks.remove(at: index)() }
}
enum DispatchQueue { static let main = ManualQueue() }
final class Handle {
    var raw: Handle { self }
    var row = dc_web_search_settings()
    var readable = true
    var status = DC_WEB_SEARCH_SAVED
    var writes = 0
    var reads = 0
    var checks = 0
    var canReadCredential = true
}
typealias NativeStoreReference = Handle
func dc_web_search_check_credential(_ h: Handle, _ revision: Int64) -> Int {
    h.checks += 1
    return h.canReadCredential && h.row.revision == revision && h.row.enabled == 1 ? 1 : 0
}
func dc_web_search_get_settings(_ h: Handle, _ value: inout dc_web_search_settings) -> Int {
    h.reads += 1
    value = h.row
    return h.readable ? 1 : 0
}
func dc_web_search_save_settings(_ h: Handle, _ revision: Int64, _ input: String?) -> dc_web_search_save_status {
    h.writes += 1
    guard h.row.revision == revision else { return DC_WEB_SEARCH_STALE }
    if h.status == DC_WEB_SEARCH_SAVED {
        h.row.revision += 1
        h.row.enabled = input == nil ? 0 : 1
    }
    return h.status
}
final class Store {
    var busy = false, creatingChat = false, switchingModel = false, hasChatRuns = false
    var deletingChats = false, workspacePlanning = false, workspaceSaving = false
    struct Review { var canApply = true }
    var workspaceReview: Review?
    TRANSITION
    var configurationReady = true, configSaving = false
    var theme = "system"
    var identityEpoch = 1
    var handle: Handle? = Handle()
    let queue = ManualQueue()
    func deliver() { queue.run(); DispatchQueue.main.run() }
}
struct Page {
    let store: Store
    var currentSection = "通用"
    PAGE_RULES
    var reason: String? { editingBlockReason }
    var configuration: String? { configurationNotice }
    var selection = "system"
    APPEARANCE
    var pending: Bool { hasPendingTheme }
}

@propertyWrapper final class State<T> {
    var wrappedValue: T
    init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}
RECEIPT
struct Search {
    let store: Store
    SEARCH_STATE
    func resetIdentity() {
        IDENTITY_CHANGE
    }
    SEARCH_ACTIONS
    func exercise() {
        let h = store.handle!
        refresh()
        check(settings == nil && message.isEmpty && !hasSavedConfiguration, "加载中不显示保存结果")
        store.deliver()
        check(!hasSavedConfiguration && !keyHint.contains("更换"), "初次未配置不给出更换提示")
        key = "fixture"
        update(key)
        update(nil)
        check(working && key.isEmpty && store.queue.tasks.count == 1, "不保留输入，更新中不重复提交")
        store.deliver()
        check(!working && settings == nil && message.isEmpty, "重新读取期间不误用旧状态")
        store.deliver()
        check(hasSavedConfiguration && keyHint.contains("仅更换") && message == "已保存到钥匙串。",
              "同版本保存回执与已保存配置一致")
        refresh()
        store.deliver()
        check(hasSavedConfiguration && message.isEmpty && key.isEmpty && h.writes == 1
              && configurationHint?.contains("配置已保存") == true && configurationHint?.contains("未验证") == true,
              "重新打开仅显示配置，不重放钥匙串回执")
        check(h.checks == 0, "首次打开、保存、重开均不主动检查凭据")
        let reads = h.reads
        checkCredential()
        checkCredential()
        store.deliver()
        check(h.checks == 1 && h.reads == reads + 1 && store.queue.tasks.isEmpty &&
              message == "本地凭据可读取。", "主动点击只检查一次，重复点击不叠加读取")
        h.canReadCredential = false
        checkCredential()
        store.deliver()
        check(h.checks == 2 && message.contains("无法读取有效的本地凭据"), "静默拒绝撤销旧结果")
        h.canReadCredential = true
        checkCredential()
        h.row.revision += 1
        store.deliver()
        store.deliver()
        check(h.checks == 3 && message.isEmpty && settings?.revision == h.row.revision,
              "版本变化只重读配置，不重查或误显旧凭据")
        h.status = DC_WEB_SEARCH_FAILED
        update("fixture")
        store.deliver()
        store.deliver()
        check(message.contains("无法更新") && hasSavedConfiguration && !message.contains("已保存")
              && configurationHint?.contains("已保存") == false,
              "更换失败保留此前配置，不能显示本次保存成功")
        h.status = DC_WEB_SEARCH_SAVED
        h.row.revision += 1
        update("fixture")
        store.deliver()
        store.deliver()
        check(message.contains("变更") && settings?.revision == h.row.revision, "版本冲突重新核对当前状态")
        update("fixture")
        store.deliver()
        h.row.revision += 1
        store.deliver()
        check(message.contains("变更") && !message.contains("钥匙串"), "回读已变更的版本不沿用旧成功回执")
        h.row.pending_cleanup = 1
        update(nil)
        store.deliver()
        store.deliver()
        check(!hasSavedConfiguration && settings?.pending_cleanup == 1 && message == "已停用。" && configurationHint == nil,
              "待清理凭据不代表已启用或已完全移除")
        h.readable = false
        refresh()
        store.deliver()
        check(settings == nil && message.contains("无法读取"), "读取失败不沿用旧配置，可重试")
        h.readable = true
        h.row.revision = 0
        h.row.enabled = 1
        refresh()
        store.deliver()
        check(!hasSavedConfiguration && settings == nil && message.contains("无法读取"), "版本无效不标为已保存")
        h.row.enabled = 2
        h.row.revision = 1
        refresh()
        store.deliver()
        check(!hasSavedConfiguration && settings == nil && message.contains("无法读取") && h.checks == 3,
              "未知启用状态拒绝展示且不触发凭据检查")
        h.row.enabled = 1
        h.row.revision = 9
        refresh()
        store.queue.run()
        h.row.enabled = 0
        refresh()
        store.queue.run()
        DispatchQueue.main.run(1)
        DispatchQueue.main.run()
        check(!hasSavedConfiguration && settings?.enabled == 0, "迟到的同身份读取不覆盖较新状态")
        store.busy = true
        update("fixture")
        store.busy = false
        update("test\u{0}invalid")
        check(store.queue.tasks.isEmpty && message.contains("格式无效"), "忙碌与无效输入继续受原守卫约束")
        update("fixture")
        store.queue.run()
        store.identityEpoch += 1
        store.handle = Handle()
        resetIdentity()
        store.queue.run()
        DispatchQueue.main.run(1)
        DispatchQueue.main.run()
        check(!hasSavedConfiguration && key.isEmpty && !working && message.isEmpty && store.queue.tasks.isEmpty,
              "切换身份后旧保存回执不能触发读取或显示成功")
        refresh()
        store.queue.run()
        store.identityEpoch += 1
        store.handle = nil
        resetIdentity()
        DispatchQueue.main.run()
        check(settings == nil && message.contains("无法读取"), "无句柄和旧身份读取回执均不冒充加载成功")
    }
}
@main enum Checks {
    static func main() {
        let s = Store()
        var page = Page(store: s)
        var total = 0
        let exceptions = ["模型", "服务商", "授权记录", "身份与家庭"]
        for section in SECTIONS + ["plugin:sample"] {
            page.currentSection = section
            for bits in 0..<256 {
                s.busy = bits & 1 != 0
                s.creatingChat = bits & 2 != 0
                s.switchingModel = bits & 4 != 0
                s.deletingChats = bits & 8 != 0
                s.workspacePlanning = bits & 16 != 0
                s.workspaceSaving = bits & 32 != 0
                s.workspaceReview = bits & 64 != 0 ? Store.Review() : nil
                s.hasChatRuns = bits & 128 != 0
                let disabled = (s.busy && !exceptions.contains(section)) || s.creatingChat
                    || s.switchingModel || s.workspaceTransitioning
                guard (page.reason != nil) == disabled else { print("FAIL", section, bits); exit(1) }
                total += 1
            }
        }
        print("PASS", total, "组原禁用逻辑对照，含四个运行中可编辑页面及插件")
        let clean = Store()
        page = Page(store: clean)
        clean.workspaceReview = Store.Review()
        check(page.reason?.contains("主窗口确认或取消") == true, "工作区等待核对需回到主窗口")
        clean.workspaceReview?.canApply = false
        check(page.reason?.contains("点“取消”") == true, "确认不可用时指明仍可取消")
        clean.workspaceReview?.canApply = true
        clean.workspaceSaving = true
        check(page.reason?.contains("保存工作区") == true, "正在保存时不要求用户再确认")
        clean.workspaceSaving = false
        clean.workspacePlanning = true
        check(page.reason?.contains("检查工作区") == true, "重新检查时提示等待结果")
        clean.workspacePlanning = false
        clean.workspaceReview = nil
        clean.deletingChats = true
        check(page.reason?.contains("删除聊天") == true, "删除聊天不误报切换工作区")
        clean.deletingChats = false
        clean.creatingChat = true
        clean.busy = true
        check(page.reason?.contains("创建聊天") == true, "优先解释正在创建聊天")
        clean.creatingChat = false
        clean.switchingModel = true
        check(page.reason?.contains("切换模型") == true, "切换模型的禁用提示")
        clean.switchingModel = false
        check(page.reason?.contains("聊天") == false, "其他忙碌操作不误称聊天运行")
        clean.hasChatRuns = true
        check(page.reason?.contains("聊天任务") == true, "其余限制解除后仍显示聊天任务")
        clean.busy = false
        check(page.reason == nil, "限制全部解除后恢复编辑")
        clean.configurationReady = false
        clean.configSaving = true
        for section in ["模型","服务商","远程主机","MCP 工具","通用","授权记录","身份与家庭"] {
            page.currentSection = section
            let model = ["模型","服务商"].contains(section)
            check((page.configuration != nil) == (model || ["远程主机","MCP 工具"].contains(section))
                && page.reason == nil, section + " 的配置提示不扩大全页禁用范围")
        }
        page.currentSection = "模型"
        clean.configurationReady = true
        check(page.configuration?.contains("保存") == true, "配置保存完成前显示原因")
        clean.configSaving = false
        check(page.configuration == nil, "保存结束移除提示")
        page.selection = "light"
        check(page.pending && clean.theme == "system", "选择皮肤仅提示待应用")
        page.selection = "system"
        check(!page.pending, "选回原设置移除待应用标记")
        page.selection = "extension:sample"
        clean.theme = page.selection
        check(!page.pending, "应用皮肤后禁用重复应用")
        page.selection = "system"
        check(page.pending, "切换跟随系统也需应用")
        Search(store: Store()).exercise()
    }
}
'''
for marker, code in (
    ("TRANSITION", between(workspace, "  var workspaceTransitioning:", "  var selectedChat:")),
    ("PAGE_RULES", between(settings, "  private var canEditDuringRun:", "  private let sidebarInset:")),
    ("SECTIONS", between(settings, "  private let builtInSections = ", "  private var sidebarSections:").split(" = ", 1)[1].strip()),
    ("APPEARANCE", between(appearance, "  private var hasPendingTheme:", "  var body:")),
    ("RECEIPT", between(web, "private struct WebSearchUpdate", "struct WebSearchSettingsView:")),
    ("SEARCH_STATE", between(web, "  @State private var settings:", "  var body:")),
    ("IDENTITY_CHANGE", between(web, ".onChange(of: store.identityEpoch) {", "\n    }\n  }").split("{", 1)[1]),
    ("SEARCH_ACTIONS", web[web.index("  private nonisolated static func readConfiguration("):web.rindex("}")]),
):
    assert fixture.count(marker) == 1
    fixture = fixture.replace(marker, code)
src = out / "Usability.swift"
src.write_text(fixture)
binary = out / "Usability"
command = ["swiftc", *language_bridge(out), "-swift-version", "5", "-parse-as-library", "-warnings-as-errors",
           "-module-cache-path", str(out / "modules"), "-I", str(app.parent / "CDesktop"),
           "-I", str(root / "include"), str(src), "-o", str(binary)]
if os.environ.get("QA20_ASAN") == "1":
    command.append("-sanitize=address")
subprocess.run(command, check=True)
subprocess.run([str(binary), *SIMPLIFIED], check=True)
