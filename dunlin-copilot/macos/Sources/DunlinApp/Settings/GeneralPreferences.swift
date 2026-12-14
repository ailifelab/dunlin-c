import Foundation

enum ChatTextSize: String, Codable, CaseIterable {
  case small, standard, large
  var title: String { switch self { case .small: return "较小"; case .standard: return "标准"; case .large: return "较大" } }
  var points: Double { switch self { case .small: return 14; case .standard: return 16; case .large: return 20 } }
}
enum ChatSendKey: String, Codable, CaseIterable {
  case returnKey = "return"
  case commandReturn
  var title: String { self == .returnKey ? "Return 发送" : "⌘ Return 发送" }
  var hint: String { self == .returnKey ? "Shift + Return 换行" : "Return 换行 · ⌘ Return 发送" }
}
enum ChatTurnTimeout: Int, Codable, CaseIterable {
  case standard = 120
  case fiveMinutes = 300
  case tenMinutes = 600
  case twentyMinutes = 1200

  var title: String { self == .standard ? "不限制整轮时长（默认）" : "\(rawValue / 60) 分钟" }
}
struct GeneralPreferences: Codable, Equatable {
  var defaultPermissionMode = "request"
  var textSize: ChatTextSize = .standard
  var sendKey: ChatSendKey = .returnKey
  var notifyOnCompletion = false
  var projectPTCOnly = false
  var projectInboxAutoTurn = false
  var suggestSkillDrafts = false
  var turnTimeout: ChatTurnTimeout = .standard
  var turnTimeoutSeconds: Int? { turnTimeout == .standard ? nil : turnTimeout.rawValue }
  init() {}
  enum CodingKeys: String, CodingKey {
    case defaultPermissionMode, textSize, sendKey, notifyOnCompletion, projectPTCOnly, projectInboxAutoTurn, suggestSkillDrafts, turnTimeout
  }
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    let mode = (try? c.decode(String.self, forKey: .defaultPermissionMode)) ?? "request"
    defaultPermissionMode = ["request", "agent", "full-access"].contains(mode) ? mode : "request"
    textSize = (try? c.decode(ChatTextSize.self, forKey: .textSize)) ?? .standard
    sendKey = (try? c.decode(ChatSendKey.self, forKey: .sendKey)) ?? .returnKey
    notifyOnCompletion = (try? c.decode(Bool.self, forKey: .notifyOnCompletion)) ?? false
    projectPTCOnly = (try? c.decode(Bool.self, forKey: .projectPTCOnly)) ?? false
    projectInboxAutoTurn = (try? c.decode(Bool.self, forKey: .projectInboxAutoTurn)) ?? false
    suggestSkillDrafts = (try? c.decode(Bool.self, forKey: .suggestSkillDrafts)) ?? false
    turnTimeout = (try? c.decode(ChatTurnTimeout.self, forKey: .turnTimeout)) ?? .standard
  }
}
