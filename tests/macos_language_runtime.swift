import CDesktop
import Foundation
import Observation
import os

// 直接链接生产偏好、插值与 C 语言表。只修改进程内的语言编号，不读用户设置。
@main struct LanguageChecks {
  @MainActor static func main() throws {
    let keys = ["en", "zh-Hans", "zh-Hant", "es"]
    let titles = ["Language", "语言", "語言", "Idioma"]
    let summaries = [
      "Subagents: 2 · #1 Running · #2 Failed", "子智能体共 2 · #1 运行中 · #2 失败",
      "子智慧代理共 2 · #1 執行中 · #2 失敗", "Subagentes: 2 · #1 En ejecución · #2 Error"
    ]
    precondition(AppLanguage.choices.map(\.name) == ["English", "简体中文", "繁體中文", "Español"])
    precondition(AppLanguage.choices.map(\.code) == keys)
    precondition(Set(AppLanguage.choices.map(\.name)).count == keys.count)
    let resolve: ([String]) -> String = { tags in
      AppLanguage.choices[AppLanguage.resolve("system", preferred: tags)].code
    }
    precondition(resolve(["fr-FR", "en_GB.UTF-8"]) == "en")
    precondition(resolve(["en-AU-u-ca-gregory"]) == "en")
    precondition(resolve(["zh-SG"]) == "zh-Hans" && resolve(["zh-Hans-HK"]) == "zh-Hans")
    precondition(resolve(["zh-Hant-CN"]) == "zh-Hant" && resolve(["zh_TW", "es"]) == "zh-Hant")
    precondition(resolve(["zh-HK"]) == "zh-Hant" && resolve(["zh-MO"]) == "zh-Hant")
    precondition(resolve(["es-MX"]) == "es" && resolve(["ja-JP"]) == "en")
    precondition(resolve([]) == "en")
    precondition(dc_language_index(nil) == -1 && dc_language_index("en--AU") == -1)
    precondition(dc_language_text(91, "settings.title") == nil && dc_language_name(99) == nil)
    precondition(dc_language_text(0, "not.a.key") == nil && dc_language_source_key(nil) == nil)
    let decoder = JSONDecoder()
    precondition(dc_language_preference_index(nil) == -1)
    for invalid in ["en-wrong", "en_GB", "en-US.UTF-8", "en\u{0}x"] {
      precondition(AppLanguage.preference(invalid) == "system")
    }
    for legacy in ["en-US", "en-GB", "en-AU"] {
      let data = try JSONEncoder().encode(["language": legacy])
      let read = try decoder.decode(GeneralPreferences.self, from: data)
      precondition(read.language == "en" && AppLanguage.preference(legacy) == "en")
      precondition(AppLanguage.resolve(legacy, preferred: ["es"]) == dc_language_preference_index("en"))
      let saved = try JSONSerialization.jsonObject(with: JSONEncoder().encode(read)) as? [String: Any]
      precondition(saved?["language"] as? String == "en")
    }
    for value in ["{}", #"{"language":"bad"}"#, #"{"language":false}"#, #"{"language":"en-US\u0000x"}"#] {
      let settings = try decoder.decode(GeneralPreferences.self, from: Data(value.utf8))
      precondition(settings.language == "system" && settings.defaultPermissionMode == "request")
    }
    let runtime = AppLanguage.shared
    runtime.apply("es")
    for (index, key) in keys.enumerated() {
      var settings = GeneralPreferences()
      settings.language = key
      settings.sendKey = .commandReturn
      let written = try JSONEncoder().encode(settings)
      let read = try decoder.decode(GeneralPreferences.self, from: written)
      precondition(settings == read)
      let observed = OSAllocatedUnfairLock(initialState: false)
      withObservationTracking {
        _ = appText("settings.language")
      } onChange: {
        observed.withLock { $0 = true }
      }
      runtime.apply(key)
      precondition(childAgentSummary(#"["running","failed"]"#) == summaries[index])
      precondition(childAgentSummary(#"["running","bad"]"#) == nil)
      func project(_ line: String) -> String? {
        guard let result = dc_language_feedback(index, line) else { return nil }
        defer { free(result) }
        return String(cString: result)
      }
      let counts = "已保存 7 次工具结果，其中 2 次失败；另有 3 次未执行、1 次未获授权、4 次结果待核对。"
      precondition(project(counts) == appText("feedback.counts_denied", "7", "2", "3", "1", "4"))
      let target = "/tmp/文件 {0} %s {1} 用户 100%.c"
      func report(_ text: String) -> String? {
        guard let rendered = dc_language_feedback_block(index, text) else { return nil }
        defer { free(rendered) }
        return String(cString: rendered)
      }
      let source = [
        "整体状态　任务未完成。清单标记完成 1/3，未完成 2 项。",
        "标记完成 · 所需工具不可用，对应操作未执行。",
        "未完成 · " + target, "", "用户文字 " + target,
        "子任务　正常返回 1/5，拒绝 2，取消 1，失败或结果未知 1。详情见子任务记录。",
        "修改记录　直接文件写入 1 次 " + target + "，其他已返回的变更操作 2 次。",
        "验证回执　本轮直接调用成功 3 次，失败 5 次，未执行 7 次。所需工具不可用，对应操作未执行。",
        "用户处理　请核对阻塞项和已发生的变更，保留已执行结果。", ""
      ].joined(separator: "\n")
      let projected = [
        appText("feedback.summary_overall_plan", appText("feedback.summary_incomplete"), appText("feedback.summary_plan", "1", "3", "2")),
        appText("feedback.summary_done", "所需工具不可用，对应操作未执行。"),
        appText("feedback.summary_open", target), "", "用户文字 " + target,
        appText("feedback.summary_children", "1", "5", "2", "1", "1"),
        appText("feedback.summary_paths", "1", target, "2"),
        appText("feedback.summary_blocked", "3", "5", "7", appText("feedback.summary_tool")),
        appText("feedback.summary_check_changes"), ""
      ].joined(separator: "\n")
      precondition(report(source) == projected && project(source) == nil)
      precondition(report(String(repeating: "a", count: 65537)) == nil)
      let invalid = "验证回执　本轮直接调用成功 3 次，失败 -1 次，未执行 7 次。"
      precondition(report(invalid) == invalid && project(invalid) == nil)
      let unknown = "整体状态　任务未完成。未知状态"
      precondition(report(unknown) == unknown)
      let action = "读取文件：\(target) · 执行成功，本次读取 82 字节"
      let expected = appText("feedback.read", appLabel("读取文件"), target, appLabel("执行成功"), "82")
      precondition(project("最近一步：" + action) == appText("feedback.last", expected))
      let quote = "读取文件：{1} · 执行成功"
      precondition(project("模型在失败后的公开说明（原文）：" + quote) == appText("feedback.note", quote))
      let advice = "请在服务恢复后继续。"
      precondition(project("本轮未完成。模型服务返回 HTTP 503。" + advice) ==
                   appText("feedback.http", "503", appLabel(advice)))
      precondition(project("本轮未完成。模型服务返回 HTTP 200。" + advice) == nil)
      precondition(project("本轮未完成。模型服务返回 HTTP 50x。" + advice) == nil)
      precondition(project(counts + " extra") == nil && project("最近一步：\n用户消息") == nil)
      precondition(project("读取文件：读取文件 · 执行成功") ==
                   appText("feedback.action", appLabel("读取文件"), "读取文件", appLabel("执行成功")))
      precondition(project("读取文件：a · b · 执行成功") == nil)
      precondition(project("最近一步：" + String(repeating: "x", count: 4096)) == nil)
      precondition(observed.withLock { $0 })
      precondition(runtime.index == index && appText("settings.language") == titles[index])
      precondition(appSourceKey("服务返回输入上限，作为保守总窗口使用") == "settings.service_returns_input_6f1cdee84")
      precondition(appLabel("服务返回输入上限，作为保守总窗口使用") == appText("settings.service_returns_input_6f1cdee84"))
      precondition(appLabel("模型\u{0}user") == "模型\u{0}user")
      let a = "100% {1}\n✨", b = "{0} %s"
      let rendered = appText("provider_usage.remaining_4b7f3daa7", a, b)
      precondition(rendered.components(separatedBy: a).count == 2 && rendered.components(separatedBy: b).count == 2)
    }
    DispatchQueue.concurrentPerform(iterations: 12000) { n in
      let index = n % keys.count
      let text = String(cString: dc_language_text(index, "settings.language"))
      precondition(text == titles[index])
    }
    print("PASS Swift/C locale matching, four observed updates, three English aliases, preference migration, exact source keys, typed receipts, literal arguments and 12000 concurrent lookups")
  }
}
