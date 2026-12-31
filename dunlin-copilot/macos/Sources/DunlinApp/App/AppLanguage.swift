import CDesktop
import Foundation
import Observation
import os

// 界面语言只属于当前身份的桌面偏好。后台回调也会构造诊断，读取时只取一次语言编号。
// 观察的是编号而非视图身份，切换语言不销毁窗口、草稿或进行中的审批。
@Observable final class AppLanguage: @unchecked Sendable {
  static let shared = AppLanguage()
  static let choices: [(code: String, name: String)] = (0..<dc_language_count()).map {
    (String(cString: dc_language_code($0)), String(cString: dc_language_name($0)))
  }

  static func preference(_ value: String?) -> String {
    guard let value, !value.utf8.contains(0) else { return "system" }
    let index = dc_language_preference_index(value)
    return index < 0 ? "system" : choices[Int(index)].code
  }

  static func resolve(_ choice: String, preferred: [String] = Locale.preferredLanguages) -> Int {
    let saved = preference(choice)
    if saved != "system", let value = choices.firstIndex(where: { $0.code == saved }) { return value }
    for tag in preferred {
      let index = dc_language_index(tag)
      if index >= 0 { return Int(index) }
    }
    return Int(dc_language_index("en"))
  }

  @ObservationIgnored private let current = OSAllocatedUnfairLock(initialState: resolve("system"))

  var index: Int {
    access(keyPath: \.index)
    return current.withLock { $0 }
  }

  var code: String { Self.choices[index].code }
  var locale: Locale { Locale(identifier: code) }

  @MainActor func apply(_ choice: String) {
    let next = Self.resolve(choice)
    guard next != current.withLock({ $0 }) else { return }
    withMutation(keyPath: \.index) { current.withLock { $0 = next } }
  }
}

func appText(_ key: String, _ arguments: String...) -> String {
  guard let value = dc_language_text(AppLanguage.shared.index, key) else {
    assertionFailure("Missing language key \(key)")
    return key
  }
  let template = String(cString: value)
  guard !arguments.isEmpty else { return template }
  // 只扫描模板。用户文本可能本身含有 {1}、百分号或换行，不能再次解释。
  var result = ""
  var rest = template[...]
  while let start = rest.firstIndex(of: "{") {
    result += rest[..<start]
    let after = rest.index(after: start)
    let digits = rest[after...].prefix(while: { $0.isASCII && $0.isNumber })
    if let n = Int(digits), arguments.indices.contains(n), rest[digits.endIndex...].first == "}" {
      result += arguments[n]
      rest = rest[rest.index(after: digits.endIndex)...]
    } else {
      result += "{"
      rest = rest[after...]
    }
  }
  return result + rest
}

// 旧偏好中的内置页面标识、下层固定诊断保持原样，仅在展示时转换。用户内容不得经过此入口。
func appLabel(_ source: String) -> String {
  guard !source.utf8.contains(0), let value = dc_language_source(AppLanguage.shared.index, source)
  else { return source }
  return String(cString: value)
}

// 兼容持久化的旧诊断，不把翻译结果作为状态或权限判断的输入。
func appSourceKey(_ source: String?) -> String? {
  guard let source, !source.utf8.contains(0), let key = dc_language_source_key(source) else { return nil }
  return String(cString: key)
}
