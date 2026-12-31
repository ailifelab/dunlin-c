import SwiftUI

// 仅供两个完整视图做类型检查。没有可用的存储、队列操作或凭据入口。
struct WorkspaceReply<T: Decodable> {
  let ok: Bool
  let error: String?
  let data: T?
}
struct GoalContinuation {
  let id: String
  let revision: Int64
}
final class WorkspaceStore: ObservableObject {
  struct Handle { let raw: OpaquePointer }
  var handle: Handle?
  var queue: DispatchQueue { fatalError() }
  var selected: String?
  var selectedChatBusy = false, busy = false, workspaceTransitioning = false
  var selectedChatStopping = false
  var identityEpoch: Int64 = 0
  var pendingIdentitySwitch: Bool?
  var chatStreamRunID: UUID?
  var goalComposerRequest: GoalComposerRequest?
  func workspaceRequest<T>(_ body: [String: Any], as: T.Type,
                           completion: @escaping (WorkspaceReply<T>) -> Void) { fatalError() }
  func readLocalView<T>(_ body: [String: Any], as: T.Type,
                        completion: @escaping (WorkspaceReply<T>) -> Void) { fatalError() }
  func isChatRunning(_ chat: String) -> Bool { fatalError() }
  func stopChatRun(_ chat: String) { fatalError() }
  func consumeGoalDraft(_ request: GoalComposerRequest) { fatalError() }
  func cancelGoalWake(chat: String?) { fatalError() }
  func scheduleGoal(_ goal: GoalContinuation, chat: String, epoch: Int64) { fatalError() }
}
func canMigrateCredentialForCommand() -> Bool { fatalError() }
struct SettingsPanel<Content: View>: View {
  init(_ title: String, @ViewBuilder content: () -> Content) { fatalError() }
  var body: some View { EmptyView() }
}
