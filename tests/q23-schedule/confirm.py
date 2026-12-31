"""在基础宿主上补入真实目标确认、可运行性判定和状态复读方法。"""
from pathlib import Path
import subprocess
import sys
s=subprocess.check_output([sys.executable,'-B','tests/q23-schedule/assemble.py'],text=True)
g=Path('dunlin-copilot/macos/Sources/DunlinApp/Chat/ChatGoalView.swift').read_text()
gate=g[g.index('  private func mayContinue('):g.index('  private func actionButton(')]
confirm=g[g.index('  private func confirm('):g.index('  private func create()')]
s=s.replace('final class WorkspaceStore {','''struct PlanDraft: Decodable { struct Review:Decodable {}; let pendingReview:Review? }
final class WorkspaceStore {
  struct Row { let model="fixture" }
  let selectedChat:Row?=Row()
  var handle:Int?=1, terminating=false, guestLocked=false, workspaceTransitioning=false
  var configRevision:Int64=1, configurationReady=true, requiresModelSelection=false
  var switchingModel=false, configSaving=false, checkingConnection=false, creatingChat=false
  var draft="", pendingAttachment:Int?, queuedAttachments:[Int]=[], attachmentsLoaded=true
  var attachmentInteraction=false, selectedChatChanges:Int?, selectedFollowupsChecking=false
  var selectedFollowupQueue:[Int]?=[]
  func followupSubmission(for chat:String)->Int? {nil}
  func needsFollowupAcknowledgment(_ chat:String)->Bool {false}
''')
s=s.replace('private final class Panel {','''private final class Panel {
  var requestID=UUID(),reason=""
  var review:GoalReview?,latest:ChatGoalRound?
  func holdWake(){}
  func didResume(){}
'''+gate+confirm)
s=s.replace('    if action=="create" || action=="edit" {','''    if action=="confirm" {
      let target=GoalReview(action:.run,original:goal!,model:"fixture",configuration:1)
      review=target
      store.draft=arg["draft"] as? String ?? ""
      if arg["changed"] != nil { store.configRevision=2 }
      confirm(target)
      if store.wake==nil { store.last=Data(#"{"ok":false,"error":"not_scheduled"}"#.utf8) }
    } else if action=="create" || action=="edit" {''')
# 测试面板是引用类型，显式捕获以匹配生产 SwiftUI 值类型的隐式 self。
s=s.replace("allowRun: { current()", "allowRun: { [self] in current()").replace("canRun(target) }) { result in","canRun(target) }) { [self] result in")
print(s)
