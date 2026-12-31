import AppKit

@main @MainActor struct VerifyRestore {
  static func main() async throws {
    setbuf(stdout,nil)
    let args = CommandLine.arguments
    let root = URL(fileURLWithPath: args[2], isDirectory:true)
    precondition(args[1]=="--data-dir" && root.path.hasPrefix(NSHomeDirectory()+"/") && root.lastPathComponent=="profiles")
    let app = NSApplication.shared
    if app.activationPolicy() != .prohibited { _ = app.setActivationPolicy(.prohibited) }
    precondition(app.activationPolicy() == .prohibited)
    let s = WorkspaceStore()
    defer { s.inboundMCP?.close() }
    func wait(_ ready: () -> Bool) async throws {
      let until = Date().addingTimeInterval(12)
      while !ready() {
        precondition(Date()<until)
        try await Task.sleep(for:.milliseconds(40))
      }
    }
    try await wait { s.configurationReady && s.chatCatalogLoaded && !s.creatingChat }
    precondition(s.rootDirectory.path==root.path && s.currentIdentity?.id=="local")
    s.selected="a"
    s.selectChat(from:nil,to:"a")
    try await wait { !s.messagesLoading && s.attachmentsLoaded && !s.selectedChatBusy }
    let window = NSWindow(contentRect:NSRect(x:0,y:0,width:720,height:620),styleMask:[.borderless],backing:.buffered,defer:false)
    window.contentView = NSHostingView(rootView:PlanDraftPanel(chat:"a").environmentObject(s))
    window.contentView?.layoutSubtreeIfNeeded()
    defer { window.contentView=nil }
    precondition(!window.isVisible)
    func ask<T:Decodable>(_ op:String,_ fields:[String:Any],_ type:T.Type,chat:String="a") async -> T {
      let body=fields.merging(["op":op,"chat":chat]) { _,new in new }
      let reply:WorkspaceReply<T> = await withCheckedContinuation { c in
        s.workspaceRequest(body,as:type) { c.resume(returning:$0) }
      }
      precondition(reply.ok,reply.error ?? op)
      return reply.data!
    }
    let page=await ask("plan.reviews",[:],PlanDraftHistory.self)
    func read<T:Decodable>(_ body:[String:Any],_ type:T.Type) async -> T {
      let result:WorkspaceReply<T> = await withCheckedContinuation { c in
        s.readLocalView(body,as:type){ c.resume(returning:$0) }
      }
      precondition(result.ok)
      return result.data!
    }
    let mode=await read(["op":"plan.status","chat":"a"],PlanModeSelection.self)
    let old=await read(["op":"plan.reviews","chat":"a","before":page.nextBefore!],PlanDraftHistory.self)
    let foreign=await ask("plan.reviews",[:],PlanDraftHistory.self,chat:"b")
    let row=old.items.last!
    let draft=await ask("plan.draft.get",[:],PlanDraft.self)
    precondition(page.items.count==20 && old.items.count==2 && row.id==1 && draft.draftRevision==22)
    print("PAGE",page.items.count,old.items.count,row.id,row.sha256,draft.draftRevision)
    let epoch=s.identityEpoch
    func choice(_ r:DraftReview,chat:String="a",principal:String="local",version:Int64?=nil,current:PlanDraft?=nil,preview:PlanModeSelection?=nil) -> PlanDraftRestore {
      PlanDraftRestore(chat:chat,principal:principal,epoch:version ?? epoch,review:r,draft:current ?? draft,mode:preview ?? mode)
    }
    func apply(_ candidate:PlanDraftRestore) async -> PlanDraft? {
      await withCheckedContinuation { c in candidate.confirm(in:s){ c.resume(returning:$0) } }
    }
    func reject(_ label:String,_ candidate:PlanDraftRestore) async {
      let result=await apply(candidate)
      precondition(result==nil,label)
      print("REJECT",label)
    }
    let selected=choice(row)
    await reject("other chat",choice(row,chat:"b"))
    await reject("foreign review",choice(foreign.items[0]))
    await reject("other principal",choice(row,principal:"other"))
    await reject("stale epoch",choice(row,version:epoch-1))
    await reject("altered stored body",choice(page.items.first!))
    let wrong=DraftReview(id:row.id,revision:row.revision,run:row.run,draftRevision:row.draftRevision,
                          plan:row.plan,sha256:String(repeating:"0",count:64),state:row.state,feedback:row.feedback)
    await reject("wrong hash",choice(wrong))
    let stale=PlanModeSelection(active:mode.active,wanted:mode.wanted,revision:mode.revision-1)
    await reject("stale mode revision",choice(row,preview:stale))
    let untouched=await ask("plan.draft.get",[:],PlanDraft.self)
    precondition(untouched.plan==draft.plan && untouched.draftRevision==22)
    let saved=await apply(selected)
    precondition(saved?.draftRevision==23 && saved?.pendingReview==nil && saved?.plan==row.plan)
    print("RESTORED",row.state,row.id,row.sha256,saved!.draftRevision,saved!.plan)
    await reject("duplicate confirmation",selected)
    let pendingChoice=choice(row,current:saved)
    let pending=await ask("plan.draft.submit",["draftRevision":23],DraftReview.self)
    await reject("pending after preview, unchanged revision",pendingChoice)
    await reject("submitted source",choice(pending,current:saved))
    let check=await ask("plan.draft.get",[:],PlanDraft.self)
    precondition(check.pendingReview?.id==pending.id && check.draftRevision==23 && check.plan==row.plan)
    precondition(!window.isVisible && app.activationPolicy() == .prohibited)
    print("PASS offscreen panel and production confirmation handler, unchanged pending",pending.id)
  }
}
