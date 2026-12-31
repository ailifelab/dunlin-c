import SwiftUI

// 独立类型检查只提供未纳入测试的设置容器及其他窗口依赖。
struct SettingsPanel<Content: View>: View {
  let body: Content
  init(_ label:String,@ViewBuilder content:()->Content) { body = content() }
}
struct SheetDismissButton: View {
  init(_ label:String,dismiss:DismissAction) {}
  var body:some View { EmptyView() }
}
extension WorkspaceStore: ObservableObject {
  var themeSurface: Color { .clear }
  var selectedChatBusy: Bool { false }
  var followupPauseReason: String? { nil }
  var canContinueFollowups: Bool { false }
  func continueQueuedFollowups() { fatalError() }
  struct Preferences {
    var textSize: Self { self }
    var points: CGFloat { 14 }
  }
  var generalPreferences: Preferences { Preferences() }
  struct Identity {
    var epoch:Int64
    var id, directory:String
    var hidden:Bool
  }
  var rootDirectory:URL { directory }
  var currentIdentity:Identity? { nil }
  var inboundMCP:Handle? { nil }
  func workspaceRequest<T:Decodable>(_ params:[String:Any],as:T.Type,completion:(WorkspaceReply<T>)->Void) { fatalError() }
}
