import AppKit
import SwiftUI
import CryptoKit
import CDesktop
@testable import Dunlin_Copilot

struct CheckError: Error, CustomStringConvertible { let description: String }
struct Mode: Decodable { let active, wanted: Bool; let revision: Int64 }
@MainActor final class Toggle: ObservableObject {
  @Published var request: UUID?
  var selected: Bool?
}
struct Controls: View {
  @ObservedObject var toggle: Toggle
  var body: some View {
    VStack {
      PlanModeButton(toggleRequest: toggle.request, selectionChanged: { toggle.selected = $0 })
      QueuedMessagesView()
    }
  }
}
@main @MainActor struct ChatCheck {
  static func main() async {
    setbuf(stdout,nil)
    do { try await run() } catch { print("FAIL", error); exit(1) }
  }
  static func run() async throws {
    let args = CommandLine.arguments
    let root = URL(fileURLWithPath:args[2],isDirectory:true)
    let parent = root.deletingLastPathComponent()
    precondition(args[1]=="--data-dir" && root.path.hasPrefix(NSHomeDirectory()+"/") && root.lastPathComponent=="profiles")
    let scenario = args[3]
    let app = NSApplication.shared
    if app.activationPolicy() != .prohibited { _ = app.setActivationPolicy(.prohibited) }
    print("ACTIVATION",app.activationPolicy().rawValue)
    precondition(app.activationPolicy() == .prohibited)
    let s = WorkspaceStore()
    defer { s.inboundMCP?.close() }
    func check(_ value:Bool,_ name:String) throws {
      if !value { throw CheckError(description:"\(name) error=\(s.error) attachment=\(s.attachmentError)") }
    }
    func wait(_ name:String,_ done:()->Bool) async throws {
      let until = Date().addingTimeInterval(12)
      while !done() {
        try check(Date()<until,"timeout "+name+" busy=\(s.busy) draft=\(s.draft) queue=\(s.selectedFollowupQueue?.count ?? -1)")
        try await Task.sleep(for:.milliseconds(40))
      }
    }
    try await wait("startup"){ s.configurationReady && s.chatCatalogLoaded && !s.creatingChat }
    try check(s.rootDirectory.path==root.path && s.currentIdentity?.id=="local","identity")
    s.selected = "a"; s.selectChat(from:nil,to:"a")
    try await wait("selection"){ !s.messagesLoading && s.attachmentsLoaded && s.selectedFollowupQueue != nil && s.profileID=="fixture" }
    print("READY",scenario,"identity=local","epoch",s.identityEpoch,"chat",s.selected ?? "-", "model",s.profileID)
    let toggle = Toggle()
    let window = NSWindow(contentRect:NSRect(x:0,y:0,width:720,height:480),styleMask:[.borderless],backing:.buffered,defer:false)
    window.contentView = NSHostingView(rootView:Controls(toggle:toggle).environmentObject(s))
    window.contentView?.layoutSubtreeIfNeeded()
    try check(!window.isVisible && app.activationPolicy() == .prohibited,"offscreen")
    defer { window.contentView = nil }
    func request<T:Decodable>(_ op:String,_ params:[String:Any],_ type:T.Type, reject:Bool=false) async throws -> T? {
      let q = params.merging(["op":op,"chat":"a"]){ value,_ in value }
      let reply:WorkspaceReply<T> = await withCheckedContinuation { c in
        s.workspaceRequest(q,as:type) { c.resume(returning:$0) }
      }
      print("APP",op,"ok",reply.ok,reply.error ?? "")
      try check(reply.ok != reject,op)
      return reply.data
    }
    func load(_ row:ChatAttachment) async throws -> AttachmentPayload {
      let reply:WorkspaceReply<AttachmentPayload> = await withCheckedContinuation { c in
        s.readAttachment(row,chat:"a"){ c.resume(returning:$0) }
      }
      try check(reply.ok && reply.data?.sha256==row.sha256,"read attachment")
      return reply.data!
    }
    let first=parent.appendingPathComponent("one/same.txt"), second=parent.appendingPathComponent("two/same.txt")
    func addFiles() async throws {
      s.addAttachmentFiles([first,second])
      try await wait("two files"){s.attachmentsLoaded && !s.attachmentBusy && s.queuedAttachments.count==2}
      let rows=s.queuedAttachments
      try check(rows[0].id != rows[1].id && rows[0].sha256 != rows[1].sha256 && rows[0].name==rows[1].name,"same name")
      for (i,row) in rows.enumerated() {
        let data=try await load(row)
        let raw=data.opaqueFile ?? Data((data.text ?? "").utf8)
        try check(String(decoding:raw,as:UTF8.self)==["FILE_ONE","FILE_TWO"][i],"payload")
        print("ATTACH",row.id,row.name,row.sha256,row.bytes,row.format)
      }
    }
    func png() async throws {
      let bytes=try Data(contentsOf:parent.appendingPathComponent("pic.png"))
      s.previewAttachmentBytes(bytes,name:"pic.png",origin:"clipboard")
      try await wait("png preview"){!s.attachmentBusy && s.attachmentSelection != nil}
      try check(s.pendingAttachment==nil,"preview must not stage")
      s.addSelectedAttachment(s.attachmentSelection!)
      try await wait("png stage"){!s.attachmentBusy && s.pendingAttachment != nil && s.attachmentsLoaded}
      let data=try await load(s.pendingAttachment!)
      try check(data.width==2 && data.height==2 && data.png.flatMap { NSImage(data:$0) } != nil,"png decode")
      print("PNG",data.sha256,data.width,data.height)
    }
    if scenario=="files" {
      try await addFiles()
      let old=s.attachmentQueueRevision!, firstRow=s.queuedAttachments[0]
      s.removeAttachment(firstRow)
      try await wait("remove"){s.attachmentsLoaded && !s.attachmentBusy && s.queuedAttachments.count==1}
      _ = try await request("attachments.removeQueued",["id":s.queuedAttachments[0].id,"revision":old],JSONValue.self,reject:true)
      try await png()
      try check(s.queuedAttachments.count==1 && s.messages.isEmpty,"preview no send")
      print("PASS C01 same-name, exact read, stale removal denied, retained PNG and second file")
    }
    if scenario=="queue" {
      let item=s.selectedFollowupQueue!.items.first!
      try check(item.text=="CLI_ORIGINAL" && item.attachmentCount==1,"CLI frozen row")
      func edit(_ text:String) async -> String? {
        await withCheckedContinuation { c in
          s.editFollowup(item,chat:"a",epoch:s.identityEpoch,text:text){ c.resume(returning:$0) }
        }
      }
      try check(await edit("MAC_EDIT")==nil,"edit")
      try check(await edit("STALE") != nil,"stale edit")
      s.withdrawFollowup(item,chat:"a")
      try await wait("stale withdrawal"){ !s.isEditingFollowup(in:"a") }
      let revised=s.selectedFollowupQueue!.items[0]
      try check(revised.id==item.id && revised.receipt==item.receipt && revised.version != item.version && revised.text=="MAC_EDIT" && revised.attachmentCount==1,"changed")
      s.withdrawFollowup(revised,chat:"a")
      try await wait("withdraw"){ !s.isEditingFollowup(in:"a") && s.selectedFollowupQueue?.count==0 }
      try check(s.pendingAttachment?.name=="keep.txt" && s.draft=="KEEP_DRAFT","draft or file lost")
      print("PASS C02 receipt",item.receipt,"versions",item.version!,revised.version!,"frozen row removed, unrelated draft/attachment intact")
    }
    if scenario=="restore" {
      let draft=try await request("plan.draft.get",[:],PlanDraft.self)!
      try check(draft.plan=="# Restore" && draft.draftRevision==3 && draft.pendingReview==nil,"CLI restored new version")
      let history=try await request("plan.reviews",[:],PlanDraftHistory.self)!
      try check(history.items.count==1 && history.items.first?.feedback=="Scope" && history.items.first?.state=="returned","prior review preserved")
      print("PASS C06 CLI restored draft in Mac",draft.plan,draft.draftRevision)
    }
    if scenario=="plans" || scenario=="pending" {
      try await wait("offscreen plan status"){ toggle.selected == false }
      toggle.request=UUID()
      try await wait("plan button toggle"){ toggle.selected == true }
      let status=try await request("plan.status",[:],Mode.self)!
      try check(status.active && status.revision==1,"mode")
      let text="# Q23 复核\n\n仅本地检查。\n"
      let draft=try await request("plan.draft.save",["draftRevision":0,"plan":text],PlanDraft.self)!
      try check(draft.plan==text && draft.draftRevision==1,"draft")
      _ = try await request("plan.draft.save",["draftRevision":0,"plan":"# stale"],PlanDraft.self,reject:true)
      let submitted=try await request("plan.draft.submit",["draftRevision":1],DraftReview.self)!
      try check(submitted.label=="待审核" && submitted.plan==text,"submit")
      func decide(_ r:DraftReview,_ choice:String,_ hash:String,_ stale:Bool=false) async throws -> DraftReview? {
        var fields:[String:Any]=["draftRevision":r.draftRevision!,"review":r.id,"sha256":hash,"decision":choice]
        if choice=="returned" { fields["feedback"]="请补充范围" }
        return try await request("plan.draft.decide",fields,DraftReview.self,reject:stale)
      }
      _ = try await decide(submitted,"returned",String(repeating:"0",count:64),true)
      _ = try await request("plan.draft.decide",["draftRevision":0,"review":submitted.id,"sha256":submitted.sha256,"decision":"dismissed"],DraftReview.self,reject:true)
      _ = try await request("plan.draft.decide",["draftRevision":1,"review":submitted.id+1,"sha256":submitted.sha256,"decision":"dismissed"],DraftReview.self,reject:true)
      if scenario=="plans" {
        let returned=try await decide(submitted,"returned",submitted.sha256)!
        try check(returned.label=="已退回" && returned.feedback=="请补充范围","return")
        _ = try await decide(submitted,"returned",submitted.sha256,true)
        let history:WorkspaceReply<PlanDraftHistory> = await withCheckedContinuation { c in
          s.readLocalView(["op":"plan.reviews","chat":"a"],as:PlanDraftHistory.self){ c.resume(returning:$0) }
        }
        let prior=history.data!.items[0]
        try check(prior.plan==text && prior.feedback==returned.feedback,"history")
        let newer=try await request("plan.draft.save",["draftRevision":1,"plan":""],PlanDraft.self)!
        try check(newer.plan.isEmpty && newer.draftRevision==2,"clear")
        let restored=try await request("plan.draft.save",["draftRevision":newer.draftRevision,"plan":prior.plan],PlanDraft.self)!
        try check(restored.draftRevision==3 && restored.plan==text && restored.pendingReview==nil,"re-save")
        let resubmit=try await request("plan.draft.submit",["draftRevision":3],DraftReview.self)!
        try check(resubmit.id != submitted.id && resubmit.sha256==submitted.sha256,"new review")
        let dismissed=try await decide(resubmit,"dismissed",resubmit.sha256)!
        try check(dismissed.state=="dismissed","dismiss")
        let again=try await request("plan.draft.save",["draftRevision":3,"plan":text],PlanDraft.self)!
        let fresh=try await request("plan.draft.submit",["draftRevision":again.draftRevision],DraftReview.self)!
        let approved=try await decide(fresh,"approved",fresh.sha256)!
        try check(approved.label=="已批准","approve self-authored fixture")
        print("PASS C05 C06 mode revision",status.revision,"reviews",submitted.id,resubmit.id,"digest",resubmit.sha256,"returned, history re-saved as draft 3, dismissed, approved",approved.id)
      }
    }
    func send(_ caption:String) async throws {
      s.draft=caption
      try await wait("send ready"){s.canSendMessage}
      s.send()
      try check(s.busy,"started")
    }
    func settle(_ count:Int) async throws {
      // 多选附件逐个占用独立的用户消息行，另有一行原始标题。
      let attachments = (scenario=="multi" || scenario=="freeze") ? 2 : 0
      try await wait("settle \(count)"){ !s.busy && !s.messagesLoading && s.attachmentsLoaded &&
        !s.selectedFollowupsChecking && s.messages.filter{$0.role=="user"}.count==count+attachments }
      if attachments>0 {
        let rows=s.messages.filter{$0.role=="user" && $0.content=="[附件] same.txt"}
        try check(rows.count==2 && rows.flatMap(\.committedAttachments).count==2,"two file rows")
        let refs=rows.flatMap(\.committedAttachments)
        for (i,row) in refs.enumerated() {
          let payload=try await load(row)
          try check(payload.text==["FILE_ONE","FILE_TWO"][i],"committed file bytes")
        }
      }
      print("USERS",s.messages.filter{$0.role=="user"}.map(\.content),"last",s.messages.last?.content ?? "-")
      try check(s.messages.last?.role=="assistant" && s.pendingAttachment==nil && s.queuedAttachments.isEmpty,"settlement")
    }
    if scenario=="image" || scenario=="only" || scenario=="multi" {
      if scenario=="multi" { try await addFiles() } else { try await png() }
      try await send(scenario=="only" ? "" : "TITLE_"+scenario)
      try await settle(1)
      print("PASS C04 direct",scenario)
    }
    if scenario=="pending" || scenario=="live" || scenario=="mode" || scenario=="freeze" {
      try await send("INITIAL_"+scenario)
      try await wait("checkpoint"){ s.livePlanCheckpoint != nil && FileManager.default.fileExists(atPath:parent.appendingPathComponent("held").path) }
      print("LIVE",scenario,s.livePlanCheckpoint!)
      if scenario=="pending" {
        try await wait("pending ready"){ toggle.selected==true }
        toggle.request=UUID()
        try await wait("pending veto"){s.error.contains("计划仍待审核") && toggle.selected==true}
        print("PASS pending Mac",s.error)
      } else if scenario=="mode" {
        try await wait("mode ready"){ toggle.selected==false }
        toggle.request=UUID()
        try await wait("active plan"){ toggle.selected==true }
        try check(s.deferPlanDraftSave(chat:"a",revision:0,text:"# Deferred Q23"),"defer save")
        try check(!s.deferPlanDraftSave(chat:"a",revision:0,text:"# Overwrite"),"duplicate deferred write")
        print("PASS C05 plan.setActive and deferred draft")
      } else if scenario=="freeze" {
        try await addFiles()
        s.draft="FROZEN_NEXT"
        try await wait("freeze ready"){s.canQueueMessage}
        s.send(); s.send()
        try await wait("freeze"){s.selectedFollowupQueue?.count==1 && s.queuedAttachments.isEmpty}
        try check(s.selectedFollowupQueue?.items[0].attachmentCount==2,"frozen files")
      } else {
        try await wait("external queue watcher"){s.selectedFollowupQueue?.items.first?.text=="CLI_EDIT"}
        s.draft="MAC_STEER"
        try await wait("steer ready"){s.canSteerMessage}
        s.steerMessage(); s.steerMessage()
        try await wait("steer"){s.selectedFollowupQueue?.count==2 && s.draft.isEmpty}
        s.draft="MAC_FIFO"
        s.send(); s.send()
        try await wait("FIFO"){s.selectedFollowupQueue?.count==3 && s.draft.isEmpty}
        print("STAGED",s.selectedFollowupQueue!.items.map(\.text))
      }
      try Data().write(to:parent.appendingPathComponent("release"))
      try await settle(scenario=="live" ? 4 : scenario=="freeze" ? 2 : 1)
      try await wait("empty"){s.selectedFollowupQueue?.count==0}
      if scenario=="mode" {
        try await wait("deferred settled"){s.pendingChatChanges(for:"a")==nil}
        let mode=try await request("plan.status",[:],Mode.self)!
        let draft=try await request("plan.draft.get",[:],PlanDraft.self)!
        print("MODE",mode.active,mode.wanted,mode.revision,draft.plan,draft.draftRevision)
        try check(mode.wanted && mode.revision==1 && draft.plan=="# Deferred Q23" && draft.draftRevision==1,"mode state")
      }
      print("PASS settled",scenario)
    }
    try check(!window.isVisible,"window shown")
  }
}
