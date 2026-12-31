import Foundation
import CDesktop

// 将工作队列停在提交边界。测试不解析凭据，也不允许任何模拟指针进入服务。
final class NativeStoreReference: @unchecked Sendable {
  var raw: OpaquePointer { fatalError() }
  init(raw: OpaquePointer? = nil) {}
}
final class Callbacks: @unchecked Sendable {
  func isCancelled() -> Bool { false }
}
struct Profile { let id: String }
func modelCredential(_ profile: Profile, directory: URL, allowInteraction: Bool) -> Result<String, Error> {
  fatalError()
}
final class RecordedQueue {
  var submitted = 0
  func async(_ body: @escaping () -> Void) { submitted += 1 }
}
struct WorkspaceReply<T> { let ok: Bool; let data: T? }
final class WorkspaceStore {
  var pendingIdentitySwitch: String?
  var terminating=false, stopping=false, hasChatRuns=false, configurationReady=true
  var switchingModel=false, configSaving=false, checkingConnection=false
  var busy=false, workspaceTransitioning=false, creatingChat=false, attachmentInteraction=false
  var mediaCallID: String?
  var handle: NativeStoreReference? = NativeStoreReference()
  var agentWorkers = [String:Callbacks](), helperWorkers = [String:Callbacks]()
  var currentIdentity: Profile? = Profile(id:"local")
  var configRevision: Int64=1, identityEpoch: Int64=2
  var helperReading=false, agentQueueRunning=false
  let queue=RecordedQueue()
  let directory=FileManager.default.temporaryDirectory
  let profiles=[Profile(id:"fixture")]
  var reads = [([NativeModelHelper])->Void]()
  func readLocalView<T:Decodable>(_ body:[String:Any], as: T.Type, completion:@escaping (WorkspaceReply<T>)->Void) {
    precondition(body["op"] as? String == "helpers.pending")
    reads.append { jobs in completion(WorkspaceReply(ok:true,data:jobs as? T)) }
  }
  func startNativePluginJobs() {}
}

@main struct Control {
  static func main() {
    let jobs=["first","second","third"].map { NativeModelHelper(id:$0, model:"fixture",revision:1) }
    let request=NativeHelperControl(id:"third",identity:"local",action:"run",epoch:2,revision:1)
    let store=WorkspaceStore()
    store.startNativeModelHelpers()
    store.startNativeModelHelpers()
    precondition(store.reads.count==1)
    store.handleHelperControl(request,allowRun:true)
    guard store.reads.count == 2 else { print("FAIL explicit request lost during scan"); exit(1) }
    store.reads[1](jobs)
    precondition(store.helperReading && store.helperWorkers.count==1 && store.helperWorkers["third"] != nil)
    store.reads[0](jobs)
    precondition(!store.helperReading && store.helperWorkers.count==2 && store.queue.submitted==2)
    store.handleHelperControl(NativeHelperControl(id:"third",identity:"local",action:"cancel",epoch:2,revision:1),allowRun:false)
    precondition(store.queue.submitted==3)
    print("PASS explicit control during scan, two slots, cancellation when busy")
    for mutate: (WorkspaceStore)->Void in [
      { $0.identityEpoch += 1 }, { $0.configRevision += 1 }, { $0.terminating=true },
      { $0.workspaceTransitioning=true }, { $0.creatingChat=true }, { $0.attachmentInteraction=true },
      { $0.mediaCallID="call" }, { $0.currentIdentity=Profile(id:"other") }, { $0.hasChatRuns=true }
    ] {
      let s=WorkspaceStore()
      s.handleHelperControl(request,allowRun:false)
      precondition(s.reads.isEmpty)
      s.handleHelperControl(request,allowRun:true)
      mutate(s)
      s.reads[0](jobs)
      precondition(s.queue.submitted==0)
    }
    print("PASS forbidden runs, changed epoch, identity, revision, termination and occupied workspace")
  }
}
