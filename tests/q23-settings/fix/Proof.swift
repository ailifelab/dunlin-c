@main struct Proof {
  @MainActor static func main() {
    let path = CommandLine.arguments[1], test = CommandLine.arguments[2]
    let catalog = dc_identity_open(path)!
    defer { dc_identity_close(catalog) }
    let owner = NativeStoreReference(raw: dc_open(path)!)
    precondition(dc_bind_identity(owner.raw, "local") != 0)
    let s = WorkspaceStore()
    func chats() -> [Chat] { s.decode(dc_chats(owner.raw), as: [Chat].self)! }
    func update(_ json: String) {
      precondition(s.decode(dc_workspace_request(owner.raw, json), as: WorkspaceReply<NoData>.self)?.ok == true)
    }
    let p = s.decode(dc_workspace_request(owner.raw, #"{"op":"projects.list"}"#), as: WorkspaceReply<[ProjectRecord]>.self)!.data!.first!
    var f = ProjectFilter(query: " OWNED-WORK ", policy: "readOnly", model: "m0", available: true)
    precondition(f.matches(p))
    f.query = "项目"
    precondition(f.matches(p))
    f.model = ""
    precondition(!f.matches(p))
    var other = p
    other.model = ""
    precondition(f.matches(other))
    f.policy = "noTools"
    precondition(!f.matches(other))
    f.policy = nil
    f.available = false
    precondition(!f.matches(other))
    other.available = false
    precondition(f.matches(other) && ProjectFilter().matches(p))
    f.query = "不存在"
    precondition(!f.matches(other))
    print("PASS filter AND name/path policy model global availability reset")
    other.revision += 1
    precondition(s.projectRemovalReview(owner,"local",other) == nil)
    precondition(s.projectRemovalReview(owner,"wrong",p) == nil)
    let r = s.projectRemovalReview(owner,"local",p)!
    precondition(r.members.count == 4 && r.members.filter(\.archived).count == 1)
    precondition(r.cleanup.reduce(0){$0+$1.messages} == 4)
    print("PASS review 4 members 1 archived 4 messages stale revision and wrong identity rejected")
    for (i, mode) in ["keep","archive","delete",nil].enumerated() {
      precondition(ProjectRemovalMode.choice(.init(rawValue:1000+i))?.rawValue == mode)
    }
    precondition(ProjectRemovalMode.choice(.cancel) == nil)
    if test == "cancel" {
      NSApplication.shared.setActivationPolicy(.prohibited)
      let a = r.alert()
      precondition(!a.window.isVisible && a.window.defaultButtonCell == nil)
      precondition(a.buttons.map{$0.accessibilityIdentifier()} == ["project.remove.keep","project.remove.archive","project.remove.confirm","project.remove.cancel"])
      precondition(a.buttons.map{$0.hasDestructiveAction} == [false,false,true,false])
      precondition(a.buttons[3].keyEquivalent == "\u{1b}" && !a.informativeText.contains("private-"))
      precondition((a.accessoryView as? NSTextField)?.stringValue == p.path)
      print("PASS offscreen NSAlert choices, no default, escape cancels, no clicks")
      return
    }
    if test == "draft" {
      update(#"{"op":"chats.update","id":"origin","field":"draft","value":"private-xxxxx"}"#)
      let changed = s.projectRemovalReview(owner,"local",p)!
      precondition(changed.fingerprint != r.fingerprint)
    }
    if test == "member" {
      precondition(dc_add_chat(owner.raw,"later","later",p.path) != 0)
      update(#"{"op":"chats.update","id":"later","field":"archived","value":true}"#)
      let changed = s.projectRemovalReview(owner,"local",p)!
      precondition(changed.members.count == 5 && changed.project.chatCount == p.chatCount)
    }
    let before = chats()
    let mode = ProjectRemovalMode(rawValue:test) ?? .delete
    let result = s.applyProjectRemoval(owner,"local",r,mode)!
    if ["member","draft","rollback"].contains(test) {
      precondition(!result.ok && chats() == before)
      print("PASS rejection",test)
      return
    }
    precondition(result.ok)
    let after = chats()
    precondition(after.contains { $0.id == "other" && !$0.archived })
    if mode == .delete {
      precondition(after.count == 1 && result.data!.deletedChats.count == 4)
    } else {
      precondition(after.count == 5)
      for row in after where row.id != "other" {
        precondition(row.project.isEmpty && row.archived == (mode == .archive || row.id == "third"))
      }
    }
    precondition(s.applyProjectRemoval(owner,"local",r,mode)?.ok == false && after == chats())
    print("PASS",test,"remaining",after.count,"old confirmation rejected")
  }
}
