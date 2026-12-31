import Foundation
import CDesktop

struct NativeHelperControl: Decodable {
  let id, identity, action: String
  let epoch, revision: Int64
}

struct NativeModelHelper:Decodable {
  let id:String
  let model:String
  let revision:Int64
}
extension WorkspaceStore {
  private var canStartNativeModelHelpers: Bool {
    pendingIdentitySwitch == nil && !workspaceTransitioning && !creatingChat && !attachmentInteraction &&
      mediaCallID == nil && !terminating && !stopping && !hasChatRuns &&
      configurationReady && !switchingModel && !configSaving && !checkingConnection && handle != nil &&
      (!busy || !agentWorkers.isEmpty || !helperWorkers.isEmpty)
  }

  // Only C-eligible helpers from an explicit original workbench action enter.
  // The Node host never receives profile JSON, Keychain references or secrets.
  func handleHelperControl(_ request: NativeHelperControl, allowRun: Bool) {
    guard currentIdentity?.id == request.identity, identityEpoch == request.epoch,
          pendingIdentitySwitch == nil, !workspaceTransitioning, !terminating,
          let owner = handle else { return }
    // 取消不需要空闲执行位，服务按任务及原版本处理。不能用全局停止代替。
    if request.action == "cancel" {
      queue.async { _ = dc_helper_cancel(owner.raw, request.id, request.revision) }
      return
    }
    guard request.action == "run", allowRun, !creatingChat, !attachmentInteraction,
          mediaCallID == nil, request.revision == configRevision else { return }
    startNativeModelHelpers(only: request)
  }

  func startNativeModelHelpers(only request: NativeHelperControl? = nil) {
    // 自动扫描合并，显式控制单独核对。两个回调都必须通过主线程占位和数据库领取。
    guard canStartNativeModelHelpers, request != nil || !helperReading else { return }
    if request == nil { helperReading=true }
    let epoch=identityEpoch
    readLocalView(["op":"helpers.pending"],as:[NativeModelHelper].self){result in
      guard self.identityEpoch==epoch else{return}
      if let request {
        guard self.currentIdentity?.id == request.identity, request.epoch == epoch else { return }
      } else {
        self.helperReading=false
      }
      guard self.canStartNativeModelHelpers, result.ok, let jobs = result.data else { return }
      for job in jobs where self.helperWorkers[job.id]==nil {
        if let request, request.id != job.id || request.revision != job.revision { continue }
        if self.helperWorkers.count+self.agentWorkers.count >= (self.agentLimits?.concurrency ?? 0) {break}
        guard job.revision==self.configRevision,
          let profile=self.profiles.first(where:{$0.id==job.model}),let owner=self.handle else{continue}
        let callbacks=Callbacks()
        self.helperWorkers[job.id]=callbacks;self.busy=true
        let credentialDirectory=self.directory
        self.queue.async {
          guard let raw=dc_open_agent_worker(owner.raw) else {
            _ = dc_helper_cancel(owner.raw,job.id,job.revision)
            DispatchQueue.main.async{self.finishNativeHelper(job.id,epoch:epoch)};return
          }
          let worker=NativeStoreReference(raw:raw)
          DispatchQueue.global(qos:.userInitiated).async {
            if case .success(let secret)=modelCredential(profile,directory:credentialDirectory,allowInteraction:false) {
              var hooks=dc_hooks(user:Unmanaged.passUnretained(callbacks).toOpaque(),event:nil,approve:nil,cancelled:{raw in
                guard let raw else{return 1}
                return Unmanaged<Callbacks>.fromOpaque(raw).takeUnretainedValue().isCancelled() ? 1:0
              })
              if let result=dc_helper_execute(worker.raw,job.id,job.revision,secret,&hooks){dc_free(result)}
            } else {_ = dc_helper_cancel(worker.raw,job.id,job.revision)}
            DispatchQueue.main.async{self.finishNativeHelper(job.id,epoch:epoch)}
          }
        }
      }
    }
  }
  private func finishNativeHelper(_ id:String,epoch:Int64) {
    guard identityEpoch==epoch else{return}
    helperWorkers.removeValue(forKey:id)
    if helperWorkers.isEmpty && agentWorkers.isEmpty && !agentQueueRunning {
      busy=hasChatRuns
      if !busy { stopping=false }
    }
    startNativeModelHelpers()
    startNativePluginJobs()
  }
}
