import CDesktop
import AppKit
import Foundation
import Combine
private struct Failure:Error,CustomStringConvertible {let description:String}
@MainActor private func check(_ condition:Bool,_ message:String)throws {if !condition{throw Failure(description:message)}}
@MainActor private func wait(_ message:String,_ condition:()->Bool)async throws {
 let deadline=Date().addingTimeInterval(15)
 while !condition(){if Date()>deadline{throw Failure(description:"timeout: "+message)};try await Task.sleep(nanoseconds:10_000_000)}
}
@main private struct DropStoreChecks {
 @MainActor static func main()async {
  do{try await run();print("PASS Swift controller/C store: text and binary file drops, durable dropped paths, preserved draft and owner, original byte export, stale selection refusal, per-file removal and screenshot state.")}
  catch{print("FAIL \(error)");exit(1)}
 }
 @MainActor static func run()async throws {
  let args=ProcessInfo.processInfo.arguments
  guard let index=args.firstIndex(of:"--data-dir"),index+1<args.count else{throw Failure(description:"owned data root required")}
  let directory=URL(fileURLWithPath:args[index+1],isDirectory:true)
  let cold=args.contains("--verify-cold-draft")
  try check((directory.path.contains("/build/account-model-refinement-20261115/") ||
    directory.path.contains("/build/b02-native-file-20261123/") ||
    directory.path.contains("/build/desktop/dropped-path-draft.")) &&
    FileManager.default.fileExists(atPath:directory.path)==cold,"refuse reused/non-owned data root")
  _ = NSApplication.shared
  let store=WorkspaceStore()
  try check(store.rootDirectory.standardizedFileURL==directory.standardizedFileURL,"wrong root")
  try await wait("bootstrap"){store.handle != nil && store.configurationReady && store.chatCatalogLoaded}
  guard let handle=store.handle else{throw Failure(description:"C owner missing")}
  let writer=store.queue
  func request<T:Decodable>(_ body:[String:Any],as:T.Type)async ->WorkspaceReply<T>? {
   let raw=String(data:try! JSONSerialization.data(withJSONObject:body),encoding:.utf8)!
   return await withCheckedContinuation{next in writer.async{next.resume(returning:store.decode(dc_workspace_request(handle.raw,raw),as:WorkspaceReply<T>.self))}}
  }
  let files=directory.deletingLastPathComponent().appendingPathComponent("files",isDirectory:true)
  let urls=[files.appendingPathComponent("alpha file.txt"),files.appendingPathComponent("beta.txt")]
  let expected="keep existing draft\n"+urls.map(\.path).joined(separator:"\n")
  if cold {
   store.selected="a";store.selectChat(from:nil,to:"a");store.route="chat"
   try await wait("cold restore of dropped paths"){!store.messagesLoading && store.attachmentsLoaded && store.draft==expected}
   try check(store.queuedAttachments.count==2,"cold reopen lost pending files")
   return
  }
  func waitForSavedDraft(_ expected:String) async throws {
   var saved:String?
   let deadline=Date().addingTimeInterval(3)
   repeat {
    saved=await request(["op":"chats.metadata","id":"a"],as:ChatMetadata.self)?.data?.draft
    if saved==expected{return}
    try await Task.sleep(nanoseconds:25_000_000)
   }while Date()<deadline
   throw Failure(description:"draft never persisted. Saved: \(saved ?? "<unavailable>")")
  }
  var model=ModelProfile();model.id="drop-owned";model.name="Owned drop controller";model.endpoint="http://127.0.0.1:9/v1";model.authentication="none";model.maxOutput=256;model.inputModalities=["text"]
  let encoded=try JSONSerialization.jsonObject(with:JSONEncoder().encode([model]))
  let config=await request(["op":"config.save","revision":store.configRevision,"models":encoded,"providers":[]],as:ConfigRegistry.self)
  try check(config?.ok==true && config?.data != nil,"config fixture");store.acceptConfiguration(config!.data!);store.defaultProfileID=model.id;store.profileID=model.id
  try FileManager.default.createDirectory(at:files,withIntermediateDirectories:false,attributes:[.posixPermissions:0o700])
  try "owned alpha".write(to:urls[0],atomically:true,encoding:.utf8);try "owned beta".write(to:urls[1],atomically:true,encoding:.utf8)
  let created:Bool=await withCheckedContinuation{next in writer.async{next.resume(returning:dc_add_chat(handle.raw,"a","A",files.path) != 0 && dc_add_chat(handle.raw,"b","B",files.path) != 0)}}
  try check(created,"chats")
  for id in ["a","b"]{let r=await request(["op":"chats.update","id":id,"field":"model","value":model.id],as:NoData.self);try check(r?.ok==true,"model binding")}
  store.reload();try await wait("chat catalog"){store.chats.count==2};store.selected="a";store.selectChat(from:nil,to:"a");store.route="chat"
  try await wait("A selected"){!store.messagesLoading && store.attachmentsLoaded && store.canEditAttachment}
  store.editDraft("keep existing draft")
  try await waitForSavedDraft("keep existing draft")
  try check(store.receiveFileDrop(urls.map{NSItemProvider(object:$0 as NSURL)},asPaths:true),"input rejected file providers")
  try await wait("absolute paths"){store.draft==expected}
  try await waitForSavedDraft(expected)
  try check(store.queuedAttachments.isEmpty,"input drop staged attachments")
  try check(store.receiveFileDrop(urls.map{NSItemProvider(object:$0 as NSURL)},asPaths:false) && store.attachmentBusy,"attachment drop did not begin")
  try await wait("two pending files"){store.queuedAttachments.count==2 && !store.attachmentBusy && store.attachmentsLoaded}
  try check(store.draft==expected && store.queuedAttachments.map(\.name)==["alpha file.txt","beta.txt"],"file drop replaced draft/order")
  let originalIDs=store.queuedAttachments.map(\.id)
  let invalid=NSItemProvider(item:"https://example.invalid/not-file" as NSString,typeIdentifier:FileDropReader.type)
  try check(store.receiveFileDrop([invalid],asPaths:false),"invalid file type was not handled")
  try await wait("invalid drop settled"){!store.attachmentBusy && !store.attachmentError.isEmpty}
  try check(store.canEditAttachment && store.queuedAttachments.map(\.id)==originalIDs && store.draft==expected,"invalid drop lost state or kept actions disabled")
  var publications=0;let observation=store.objectWillChange.sink{publications += 1}
  store.screenshotCapture=ScreenshotCapture{_ in};try check(!store.canEditAttachment,"capture did not disable actions")
  store.screenshotCapture=nil;try check(store.canEditAttachment && publications>=2,"capture end failed to publish restored actions");withExtendedLifetime(observation){}
  let delayed=NSItemProvider();delayed.registerDataRepresentation(forTypeIdentifier:FileDropReader.type,visibility:.all){done in DispatchQueue.global().asyncAfter(deadline:.now()+0.15){done(Data(urls[0].absoluteString.utf8),nil)};return nil}
  try check(store.receiveFileDrop([delayed],asPaths:true),"delayed provider rejected")
  store.selected="b";store.selectChat(from:"a",to:"b");try await wait("B selected"){!store.messagesLoading && store.attachmentsLoaded}
  store.draft="B must stay";try await Task.sleep(nanoseconds:250_000_000)
  try check(store.draft=="B must stay" && store.queuedAttachments.isEmpty && !store.attachmentBusy,"late drop mutated B")
  store.selected="a";store.selectChat(from:"b",to:"a");try await wait("A restored"){store.attachmentsLoaded && store.queuedAttachments.count==2}
  let remove=store.queuedAttachments[0];store.removeAttachment(remove)
  try await wait("one removed"){store.attachmentsLoaded && !store.attachmentBusy && store.queuedAttachments.count==1}
  let kept=store.queuedAttachments[0];try check(kept.id==originalIDs[1],"peer attachment lost")
  let payload:WorkspaceReply<AttachmentPayload>=await withCheckedContinuation{next in store.readAttachment(kept,chat:"a"){next.resume(returning:$0)}}
  try check(payload.ok && payload.data?.text=="owned beta","queued payload unreadable")
  let binary = files.appendingPathComponent("owned.bin")
  let original = Data([0, 255, 128, 7, 106])
  try original.write(to: binary)
  try check(store.receiveFileDrop([NSItemProvider(object:binary as NSURL)],asPaths:false),"binary file URL rejected")
  try await wait("binary drop settled"){store.attachmentsLoaded && !store.attachmentBusy}
  try check(store.queuedAttachments.count==2 && store.queuedAttachments.last?.format=="file",
    "native attachment queue refused opaque binary")
  store.viewAttachment(store.queuedAttachments.last!,chat:"a")
  try await wait("binary details"){store.attachmentSelection != nil && !store.attachmentBusy}
  let selection=store.attachmentSelection!
  try check(selection.payload.opaqueFile==original && selection.payload.record.detail.contains("二进制文件"),
    "binary details lost the opaque format or bytes")
  let destination=files.appendingPathComponent("saved.bin")
  store.exportAttachment(selection,to:destination)
  let exported=try Data(contentsOf:destination)
  try check(exported==original,"export changed binary bytes")
  store.attachmentSelection=nil
  let stale=files.appendingPathComponent("stale.bin")
  store.exportAttachment(selection,to:stale)
  try check(!FileManager.default.fileExists(atPath:stale.path),"closed attachment details wrote a file")
  try await waitForSavedDraft(expected)
 }
}
