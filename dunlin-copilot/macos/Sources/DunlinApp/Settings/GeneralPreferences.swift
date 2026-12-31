import Foundation

enum ChatTextSize: String, Codable, CaseIterable {
  case small, standard, large
  var title: String { switch self { case .small: return appText("general_preferences.smaller_b58fafc10"); case .standard: return appText("general_preferences.standard_6bea77ace"); case .large: return appText("general_preferences.bigger_ff3e02138") } }
  var points: Double { switch self { case .small: return 14; case .standard: return 16; case .large: return 20 } }
}
enum ChatSendKey: String, Codable, CaseIterable {
  case returnKey = "return"
  case commandReturn
  var title: String { self == .returnKey ? appText("general_preferences.return_send_edd9af2f3") : appText("general_preferences.unk_return_send_c924e6bbd") }
  var hint: String { self == .returnKey ? appText("general_preferences.shift_return_line_break_e6f6ca2d9") : appText("general_preferences.return_line_break_return_send_427a1d72b") }
}
enum ChatTurnTimeout: Int, Codable, CaseIterable {
  case standard = 120
  case fiveMinutes = 300
  case tenMinutes = 600
  case twentyMinutes = 1200

  var title: String { self == .standard ? appText("general_preferences.unlimited_round_duration_defau_590a3150d") : appText("quota_recovery.minutes_c65627ead", "\(rawValue / 60)") }
}
struct GeneralPreferences: Codable, Equatable {
  var language = "system"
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
    case language, defaultPermissionMode, textSize, sendKey, notifyOnCompletion, projectPTCOnly, projectInboxAutoTurn, suggestSkillDrafts, turnTimeout
  }
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    language = AppLanguage.preference(try? c.decode(String.self, forKey: .language))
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
