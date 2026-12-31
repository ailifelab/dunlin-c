import AppKit
@testable import Dunlin_Copilot

// 只提供私有拖放会话，不产生全局鼠标事件或系统拖放手势。
@MainActor final class DropInfo:NSObject,@MainActor NSDraggingInfo {
  let draggingPasteboard=NSPasteboard.withUniqueName()
  var draggingDestinationWindow:NSWindow?
  var draggingSourceOperationMask:NSDragOperation = .copy
  var draggingLocation=NSPoint.zero
  var draggedImageLocation=NSPoint.zero
  var draggedImage:NSImage? { nil }
  var draggingSource:Any? { nil }
  var draggingSequenceNumber=1
  var draggingFormation:NSDraggingFormation = .none
  var animatesToDestination=false
  var numberOfValidItemsForDrop=0
  var springLoadingHighlight:NSSpringLoadingHighlight = .none
  func resetSpringLoading(){}
  func slideDraggedImage(to screenPoint:NSPoint){}
  override func namesOfPromisedFilesDropped(atDestination dropDestination:URL)->[String]? { nil }
  func enumerateDraggingItems(options:NSDraggingItemEnumerationOptions = [],for view:NSView?,classes:[AnyClass],
    searchOptions:[NSPasteboard.ReadingOptionKey:Any] = [:],using block:(NSDraggingItem,Int,UnsafeMutablePointer<ObjCBool>)->Void) {}
}
extension Host {
  static func drop(_ s:WorkspaceStore,_ state:StateBox,_ v:NSTextView,_ home:URL) async throws {
    let paths=["甲 file.txt","beta.txt"].map{home.appendingPathComponent($0)}
    for (i,url) in paths.enumerated(){ try Data("PRIVATE-\(i)".utf8).write(to:url) }
    let drag=DropInfo()
    drag.draggingDestinationWindow=v.window
    defer { drag.draggingPasteboard.releaseGlobally() }
    try check(drag.draggingPasteboard.writeObjects(paths.map{$0 as NSURL}),"private file URLs")
    s.editDraft("prefix")
    try await wait("prefix"){v.string=="prefix"}
    v.setSelectedRange(NSRange(location:0,length:3))
    try check(v.draggingEntered(drag) == .copy && v.draggingUpdated(drag) == .copy && v.prepareForDragOperation(drag),"file drop negotiation")
    try check(v.performDragOperation(drag),"native drop accepted")
    let expected="prefix\n"+paths.map(\.path).joined(separator:"\n")
    try await wait("paths"){v.string==expected && s.draft==expected}
    try check(s.queuedAttachments.isEmpty,"editor appends ordered paths only")
    state.enabled=false
    try await wait("disabled"){!v.isEditable}
    try check(v.draggingEntered(drag).isEmpty && !v.prepareForDragOperation(drag) && !v.performDragOperation(drag),"disabled drag rejected")
    state.enabled=true
    try await wait("enabled"){v.isEditable}
    try check(v.performDragOperation(drag),"accept before draft change")
    s.editDraft("changed")
    try await wait("stale drop"){s.attachmentError.contains("草稿已变化")}
    try check(s.draft=="changed","stale paths rejected")
    let providers=paths.map{NSItemProvider(object:$0 as NSURL)}
    try check(!s.receiveFileDrop([NSItemProvider(object:"not a file" as NSString)],asPaths:false),"non-file rejected")
    try check(s.receiveFileDrop(providers,asPaths:false),"conversation drop accepted")
    try await wait("queue"){s.attachmentsLoaded && !s.attachmentBusy && s.queuedAttachments.count==2}
    let saved=s.queuedAttachments
    for (i,row) in saved.enumerated() {
      let reply:WorkspaceReply<AttachmentPayload>=await withCheckedContinuation { c in s.readAttachment(row,chat:"a"){c.resume(returning:$0)} }
      let raw=reply.data?.opaqueFile ?? Data((reply.data?.text ?? "").utf8)
      try check(reply.ok && raw==Data("PRIVATE-\(i)".utf8) && row.name==paths[i].lastPathComponent,"stored \(i) \(row.sha256)")
    }
    try check(s.receiveFileDrop(Array(repeating:providers[0],count:65),asPaths:false),"limit reported asynchronously")
    try await wait("limit"){!s.attachmentBusy && s.attachmentError.contains("64")}
    let invalid=NSItemProvider(item:Data((paths[0].absoluteString+"?query").utf8) as NSData,typeIdentifier:FileDropReader.type)
    try check(s.receiveFileDrop([providers[0],invalid],asPaths:false),"mixed batch validation")
    try await wait("invalid"){!s.attachmentBusy && s.attachmentError.contains("无法读取")}
    try check(s.draft=="changed" && s.queuedAttachments==saved && state.submitted.isEmpty,"atomic rejection keeps queue and draft")
    try check(v.performDragOperation(drag),"accept before chat switch")
    s.selected="b"; s.selectChat(from:"a",to:"b")
    try await wait("other"){s.attachmentsLoaded && v.string.isEmpty}
    try await settle(v)
    try check(s.draft.isEmpty && s.queuedAttachments.isEmpty,"other chat unaffected")
    s.selected="a"; s.selectChat(from:"b",to:"a")
    try await wait("original"){s.attachmentsLoaded && s.queuedAttachments==saved}
    try check(s.draft=="changed","original queue and draft persisted")
  }
}
