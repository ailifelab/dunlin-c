import AppKit
import SwiftUI
import CDesktop

struct CompatibilityStatus:Decodable {
  let enabled:Bool;let state:String;let node:String;let generation:Int64;let error:String;let healthy:Bool;let baseline:String
}
struct CompatibilityEngineIdentity: Decodable {
  let path: String
  let sha256: String
  let assets: String
  let assetDigest: String?
  let assetSha256: String
  let baseline: String
}
struct CompatibilityEngineImpact: Decodable, Identifiable {
  var id: String { source + ":" + package }
  let source: String
  let package: String
  let version: String
  let instance: String
  let sha256: String
  let configSha256: String
}
struct CompatibilityStorageImpact: Decodable, Identifiable {
  var id: String { source + ":" + package }
  let source:String
  let package:String
  let sha256:String?
}
struct CompatibilityWorkerProfile: Decodable {
  struct File:Decodable {let package:String;let sha256:String}
  let files:[File]
}
struct CompatibilityEnginePlan: Decodable {
  let generation: Int64
  let rollback: Int64?
  let current: CompatibilityEngineIdentity
  let target: CompatibilityEngineIdentity
  let affected: [CompatibilityEngineImpact]
  let clientStorage: [CompatibilityStorageImpact]?
  let restoreClientStorage: [CompatibilityStorageImpact]?
  let workerProfile:CompatibilityWorkerProfile?
  let review: String

  var confirmation: [String: Any] {
    var request: [String: Any] = ["op": "compat.switch", "review": review]
    if let rollback { request["rollback"] = rollback }
    else {
      request["node"] = target.path
      if let assetDigest = target.assetDigest { request["assetDigest"] = assetDigest }
    }
    return request
  }
}
struct CompatibilityEngineReceipt: Decodable, Identifiable {
  let id: Int64
  let plan: CompatibilityEnginePlan
  let state: String
  let error: String
  let oldStopped: Bool
  let rollbackAvailable: Bool

  var label: String {
    switch state {
    case "published": return "已切换"
    case "cancelled": return "已取消"
    case "failed": return "候选准备失败"
    case "stopped": return "原引擎已停止"
    case "preparing": return "正在准备"
    case "switching": return "正在切换"
    default: return "结果待核对"
    }
  }

  var previousEngineStatus: String? {
    if oldStopped { return "原引擎已确认停止" }
    if state == "failed" || state == "cancelled" { return "此次切换未进入停止原引擎的阶段" }
    return nil
  }
}
struct ExtensionEngines:Decodable {let host:String?;let dunlin:String?;let dsh:String?}
struct ExtensionClientManifest:Decodable {let slots:[String]}
struct ExtensionManifest:Decodable {
  let contextStrategy:String?;let permissionModel:String?;let packageId:String;let version:String;let upstreamVersion:String?;let adapterRevision:Int?;let displayName:String?;let kind:String;let engines:ExtensionEngines;let entry:String?;let client:ExtensionClientManifest?;let capabilities:[String]
}
func extensionEnablePermissionDescription(_ manifest: ExtensionManifest?) -> String {
  if manifest?.permissionModel == "sandboxed" {
    return "该扩展在 macOS 系统沙箱中运行，可读取自己的安装包和 Python 运行库，并写入专用数据目录。系统禁止它联网或启动子进程。"
  }
  return "该扩展以当前系统用户的权限独立运行，可直接读写文件、联网和启动进程。仅启用你信任的版本。停用不会撤销已产生的操作。"
}
struct ExtensionVersion:Decodable,Identifiable {
  var id:String{version};var label:String{guard let upstream=manifest.upstreamVersion,let revision=manifest.adapterRevision else{return version};return "\(upstream) · 适配 \(revision)"};let version:String;let digest:String;let manifest:ExtensionManifest;let quarantined:Bool;let reason:String
}
struct ExtensionRow:Decodable,Identifiable {
  var id:String{source+":"+package};let source:String;let package:String;let version:String;let enabled:Bool;let active:Bool;let runtimeID:String;let versions:[ExtensionVersion]
  var selected:ExtensionVersion?{versions.first{$0.version==version}}
}
struct ExtensionFault: Decodable, Identifiable {
  let id: Int64
  let source: String
  let package: String
  let version: String
  let phase: String
  let error: String
  let created: Int64
  let diagnostic: String?
  let diagnosticStatus: String?
  let packageDigest: String?
  let platform: String?
  let host: String?
  let environmentGeneration: Int64?
  let callID: String?
  let stopResult: String?
  let isolationResult: String?
}
struct PluginFaultNotice: Equatable {
  let faultID: Int64
  let message: String
}
enum PluginSettingsPage: Equatable {
  case inventory
  case faultLog(Int64?)
}
struct ExtensionSwitchReceipt:Decodable,Identifiable {
  let id:String
  let previousVersion:String
  let targetVersion:String
  let previousDigest:String
  let targetDigest:String
  let previousConfigurationHash:String
  let targetConfigurationHash:String
  let previousDispose:String
  let targetActivate:String
  let outcome:String
  let rollback:String
  let error:String
  let created:Int64
  let rollbackAvailable:Bool
  let rollbackDataError:String?
}
struct ExtensionRestoreReport:Decodable {let restored:Int;let failed:Int;let errors:[String]}
struct PythonStatus:Decodable {let healthy:Bool;let executable:String}
struct NativeContribution:Decodable,Identifiable {
  let id:String;let plugin:String;let kind:String;let title:String?;let command:String?;let name:String?;let scheme:String?;let tokens:[String:String]?;let body:String?;let actions:[ContributionAction]?;let sections:[ContributionSection]?
}
// Every callback is delivered only to the identity which initiated it.
extension WorkspaceStore {
  func preparePluginTermination(_ completion:@escaping(String?)->Void){
    guard !busy,!terminating else{completion("插件尚未确认停止。");return}
    terminating=true;extensionHealthTimer?.invalidate();extensionHealthTimer=nil
    extensionHealthRequest = nil
    guard handle != nil else{queue.async{DispatchQueue.main.async{completion(nil)}};return}
    // Configuration keeps a shared agent worker even when there are no chats.
    // Drain its serial queue before asking the owner for exclusive shutdown.
    let epoch = identityEpoch
    configurationQueue.async { [worker = configurationWorker] in withExtendedLifetime(worker) {} }
    configurationWorker = nil
    configurationQueue.async {
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { completion("身份已切换，请重新退出。"); return }
        self.quiesceForTermination(completion)
      }
    }
  }
  private func quiesceForTermination(_ completion:@escaping(String?)->Void) {
    extensionRequest(["op":"extensions.quiesce"],as:JSONValue.self){result in
      if result.ok {completion(nil);return}
      let message = extensionReason(result.error ?? "extension_shutdown_not_confirmed")
      // Listing the inventory records a closed worker before taking the cursor.
      // That fault remains in the history, while the Quit alert presents it once.
      self.extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self,duringPluginTermination:true) { _ in
        self.extensionRequest(["op":"extensions.faults","limit":1],as:[ExtensionFault].self,duringPluginTermination:true) { reply in
          if reply.ok, let faultID = reply.data?.first?.id {
            self.extensionHealthEpoch = self.identityEpoch
            self.extensionLastFault = max(self.extensionLastFault ?? 0, faultID)
          }
          // A refused quit leaves the current identity usable.
          guard let owner = self.handle else { completion(message); return }
          let epoch = self.identityEpoch
          self.queue.async {
            let worker = dc_open_agent_worker(owner.raw).map { NativeStoreReference(raw: $0) }
            DispatchQueue.main.async {
              if self.identityEpoch == epoch { self.configurationWorker = worker }
              completion(message)
            }
          }
        }
      }
    }
  }
  func resumePluginHealthAfterQuitFailure() {
    terminating = false
    refreshPluginPages()
    refreshThemes()
    beginExtensionHealthWatch()
  }
  func extensionRequest<T:Decodable>(_ body:[String:Any],as:T.Type,cancel:Callbacks?=nil,event:((String)->Void)?=nil,duringPluginTermination:Bool=false,completion:@escaping(WorkspaceReply<T>)->Void){
    let operation = body["op"] as? String
    let quitRead = duringPluginTermination && (operation == "extensions.list" || operation == "extensions.faults")
    if terminating && operation != "extensions.quiesce" && !quitRead {completion(WorkspaceReply(ok:false,error:"application_terminating",data:nil));return}
    guard let handle,let data=try? JSONSerialization.data(withJSONObject:body),let raw=String(data:data,encoding:.utf8) else{return}
    let epoch=identityEpoch,box=cancel ?? Callbacks()
    box.approve={_,text in DispatchQueue.main.sync {
      guard self.identityEpoch==epoch,!box.isCancelled(),let bytes=text.data(using:.utf8),let value=(try? JSONSerialization.jsonObject(with:bytes)) as? [String:Any],let question=value["question"] as? [String:Any],let title=question["question"] as? String,let detail=question["detail"] as? String,let options=question["options"] as? [[String:Any]],options.count==2 else{return 0}
      let alert=NSAlert();alert.messageText="插件操作需要确认";alert.informativeText="\(value["package"] as? String ?? "") · 仅对本次操作有效。请检查下面的变更。"
      let scroll=NSScrollView(frame:NSRect(x:0,y:0,width:620,height:260));scroll.hasVerticalScroller=true;scroll.borderType = .bezelBorder
      let text=NSTextView(frame:scroll.bounds);text.isEditable=false;text.isSelectable=true;text.font = .systemFont(ofSize:13);text.string=title+"\n\n"+detail;text.textContainerInset=NSSize(width:10,height:10);text.isVerticallyResizable=true;text.autoresizingMask = [.width];text.textContainer?.widthTracksTextView=true;scroll.documentView=text;alert.accessoryView=scroll
      alert.addButton(withTitle:options[0]["label"] as? String ?? "仅允许一次");alert.addButton(withTitle:options[1]["label"] as? String ?? "取消");alert.buttons[0].keyEquivalent="";alert.window.defaultButtonCell=nil
      return alert.runModal() == .alertFirstButtonReturn && !box.isCancelled() ? 1:0
    }}
    box.event={ [weak box] topic,text in
      DispatchQueue.main.async{if self.identityEpoch==epoch {event?(text)}}
      if topic == "compat.progress" { box?.waitForDownload() }
    }
    queue.async {
      var hooks=dc_hooks(user:Unmanaged.passUnretained(box).toOpaque(),event:{ctx,topic,text in guard let ctx,let topic,let text else{return};Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().event(String(cString:topic),String(cString:text))},approve:{ctx,name,text in guard let ctx,let name,let text else{return 0};let box=Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue();return box.isCancelled() ? 0:box.approve(String(cString:name),String(cString:text))},cancelled:{ctx in guard let ctx else{return 1};return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1:0})
      let result=self.decode(dc_extensions_call(handle.raw,raw,&hooks),as:WorkspaceReply<T>.self) ?? WorkspaceReply(ok:false,error:"扩展服务未返回有效结果",data:nil)
      DispatchQueue.main.async{if self.identityEpoch==epoch {completion(result)}}
    }
  }
  func beginExtensionHealthWatch() {
    guard !terminating,extensionHealthTimer==nil else{return}
    let timer=Timer(timeInterval:5,repeats:true) {[weak self] timer in
      guard let self else {timer.invalidate();return}
      Task { @MainActor [weak self] in self?.pollExtensionHealth() }
    }
    extensionHealthTimer=timer;RunLoop.main.add(timer,forMode:.common)
    pollExtensionHealth()
  }
  func pollExtensionHealth() {
    guard !terminating else { return }
    startNativePluginJobs()
    if extensionHealthEpoch != identityEpoch {
      extensionHealthEpoch=identityEpoch;extensionHealthRequest=nil;extensionLastFault=nil;pluginFaultNotice=nil
    }
    guard handle != nil,extensionHealthRequest==nil,!(busy && agentWorkers.isEmpty) else{return}
    let request = UUID()
    extensionHealthRequest = request
    extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self) {inventory in
      guard self.extensionHealthRequest == request else { return }
      guard inventory.ok else{self.extensionHealthRequest=nil;return}
      self.extensionRequest(["op":"extensions.faults"],as:[ExtensionFault].self) {result in
        guard self.extensionHealthRequest == request else { return }
        self.extensionHealthRequest=nil
        guard result.ok,let faults=result.data else{return}
        let newest=faults.first?.id ?? 0
        let previous = self.extensionLastFault
        self.extensionLastFault = max(previous ?? 0, newest)
        if let previous,newest>previous,let fault=faults.first {
          let installed = inventory.data?.first { $0.source == fault.source && $0.package == fault.package }
          let name = installed?.versions.first { $0.version == fault.version }?.manifest.displayName ?? fault.package
          self.pluginFaultNotice = PluginFaultNotice(faultID: fault.id, message: fault.noticeMessage(for: name))
          self.refreshPluginPages();self.refreshThemes()
        }
      }
    }
  }
  func configureExtensionAssets(){
    guard let resources=Bundle.main.resourceURL else{return}
    extensionRequest(["op":"extensions.assets","path":resources.appendingPathComponent("ExtensionAssets").path],as:CompatibilityStatus.self){assets in
      guard assets.ok else {self.beginExtensionHealthWatch();return}
      self.extensionRequest(["op":"extensions.restore"],as:ExtensionRestoreReport.self) {result in
        if !result.ok || (result.data?.failed ?? 0)>0 {self.error="部分扩展未能恢复，请在设置中的插件与兼容环境页面查看状态。"}
        self.refreshThemes();self.beginExtensionHealthWatch()
      }
    }
  }
}
private struct CompatibilityDetection: Decodable { let action: String; let node: String; let baseline: String }
struct CompatibilityView:View {
  private struct EngineHistory: Identifiable {
    let id = UUID()
    let receipts: [CompatibilityEngineReceipt]
  }
  @EnvironmentObject var store:WorkspaceStore
  var catalogAssetDigest:String? = nil
  @State private var status:CompatibilityStatus?
  @State private var node=""
  @State private var busy=false;@State private var phase="";@State private var error=""
  @State private var cancel:Callbacks?
  @State private var upgradeFailure: String?
  @State private var received:Int64=0
  @State private var total:Int64=0
  @State private var plugins:[ExtensionRow]=[]
  @State private var shop=false
  @State private var downloadPaused = false
  @State private var preparingUpgrade = false
  @State private var seenPhases: [String] = []
  private var fault: String? {
    guard !busy, status?.healthy != true, upgradeFailure == nil else { return nil }
    if status?.state == "faulted" { return status?.error.isEmpty == false ? status?.error : "compatibility_prepare_failed" }
    return nil
  }
  @State private var detected: CompatibilityDetection?
  @State private var showUpgrade = false
  @State private var engineReview: CompatibilityEnginePlan?
  @State private var engineHistory: EngineHistory?
  var body:some View {
    VStack(alignment: .leading, spacing: 18) {
      if let plan = engineReview {
        engineReviewView(plan)
      } else if let detected {
        notice("这套环境可以直接使用", "版本与服务检查通过，无需重复下载。", tint: store.themeTint)
        VStack(spacing: 0) {
          fact("环境位置", detected.node); Divider()
          fact("兼容基线", detected.baseline); Divider()
          fact("来源与完整性", "已验证")
        }.padding(.horizontal,20).background(store.themeSurface)
        HStack {
          Button("返回") { self.detected = nil }
          Button("选择其他位置…") { if chooseNode() { self.detected = nil; inspect() } }
          Spacer()
          Button("复用并开启") { node = detected.node; self.detected = nil; prepare(false) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.reuse")
        }
      } else if showUpgrade {
        Text("升级兼容环境").font(.title3.weight(.semibold))
        Text("保留现有环境，准备一套独立的新环境。").foregroundStyle(.secondary)
        VStack(spacing: 0) {
          fact("已选引擎", node.isEmpty ? "本机检测" : node); Divider()
          fact("目标兼容基线", status?.baseline ?? "等待检测"); Divider()
          fact("已安装 DSH 插件", "\(plugins.count) 个")
        }.padding(.horizontal,20).background(store.themeSurface)
        ForEach(plugins) { plugin in
          fact(plugin.selected?.manifest.displayName ?? plugin.package,
               plugin.selected?.reason.isEmpty == false ? extensionReason(plugin.selected?.reason ?? "") : "候选环境仍需验证")
        }
        Text("安装在应用专用目录。升级可能影响依赖和插件数据，切回原环境也不会撤销插件已产生的外部操作。").foregroundStyle(.secondary)
        HStack {
          Button("取消") { showUpgrade = false }.accessibilityIdentifier("compat.upgrade.cancel")
          Spacer()
          Button("升级并验证") { showUpgrade = false; prepare(true) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.upgrade.confirm")
        }
      } else if let upgradeFailure {
        notice("升级未完成", extensionReason(upgradeFailure), tint: .orange)
        VStack(spacing: 0) {
          fact("原环境状态", status?.healthy == true ? "仍可使用" : label(status?.state ?? "off")); Divider()
          fact("新环境状态", "未启用"); Divider()
          fact("插件配置", "已保留")
        }.padding(.horizontal,20).background(store.themeSurface)
        HStack {
          Button("返回原环境") { self.upgradeFailure = nil }
          Spacer()
          Button("重试升级") { self.upgradeFailure = nil; showUpgrade = true }.buttonStyle(.borderedProminent)
        }
      } else {
    VStack(alignment:.leading,spacing:36) {
      if !busy && fault == nil && status?.state != "outdated" { HStack(spacing:24) {
        VStack(alignment:.leading,spacing:6) {
          Text("启用 DSH 兼容").font(.body.weight(.medium))
          Text(status?.enabled == true ? "停用会停止接收新调用，并保留插件配置。" : "开启后检查现有环境，仅下载缺失的受支持组件。").font(.callout).foregroundStyle(.secondary)
        }
        Spacer()
        Toggle("启用 DSH 兼容",isOn:Binding(get:{status?.enabled == true},set:{if $0 {inspect()}else{disable()}}))
          .labelsHidden().toggleStyle(.switch).disabled(busy || status == nil).accessibilityIdentifier("compat.enabled")
      }.padding(.horizontal,20).frame(minHeight:65).background(store.themeSurface) }
      VStack(alignment: .leading, spacing: 10) {
        Text(busy ? (preparingUpgrade ? "正在升级兼容环境" : label(phase)) :
             fault != nil ? "兼容环境准备失败" :
             status?.healthy == true ? "兼容环境已就绪" : "当前状态：" + label(status?.state ?? "off"))
          .font(.headline.weight(.semibold))
        Text(fault.map(extensionReason) ?? (busy && preparingUpgrade ? "正在验证候选环境，原环境保留。" :
          status?.healthy == true ? "版本与服务检查通过，可安装兼容插件。" : "普通聊天、项目操作和内置功能可以正常使用。"))
          .foregroundStyle(.secondary).textSelection(.enabled)
        if busy {
          HStack {
            ProgressView().controlSize(.small)
            Text(label(phase)).foregroundStyle(.secondary)
            Spacer()
            if phase == "downloading" {
              Button(downloadPaused ? "继续下载" : "暂停") {
                downloadPaused.toggle();cancel?.setDownloadPaused(downloadPaused)
              }.accessibilityIdentifier("compat.download.pause")
            }
            Button(preparingUpgrade ? "取消本次升级" : "取消") { cancel?.cancel() }.disabled(cancel == nil)
          }
          if total > 0 && phase == "downloading" {
            ProgressView(value: Double(received), total: Double(total))
            Text("\(ByteCountFormatter.string(fromByteCount: received, countStyle: .file)) / \(ByteCountFormatter.string(fromByteCount: total, countStyle: .file))").font(.caption)
          }
        }
      }.frame(maxWidth: .infinity, alignment: .leading).padding(20)
        .background((fault != nil || status?.state == "outdated" ? Color.orange : store.themeTint).opacity(0.08), in: RoundedRectangle(cornerRadius: 12))
      if busy && cancel != nil {
        VStack(spacing: 0) {
          ForEach(["probing", "downloading", "verifying", "starting"], id: \.self) { step in
            let finished = seenPhases.contains(step) && phase != step
            let reused = ["downloading", "verifying"].contains(step) && phase == "starting" && !seenPhases.contains(step)
            fact(label(step), phase == step ? (step == "downloading" && downloadPaused ? "已暂停" : "进行中") : finished ? "已完成" : reused ? "复用本机组件" : "等待")
            if step != "starting" { Divider() }
          }
        }.padding(.horizontal, 20).background(store.themeSurface)
      } else if fault != nil {
        VStack(spacing: 0) {
          fact("环境状态", "不可用"); Divider()
          fact("DSH 插件安装", "已暂停"); Divider()
          fact("普通聊天与项目", "可继续使用")
        }.padding(.horizontal, 20).background(store.themeSurface)
      } else if status?.healthy == true {
        VStack(spacing:0) {
          fact("来源",status?.node ?? "");Divider()
          fact("兼容基线",status?.baseline ?? "");Divider()
          fact("版本与服务检查","通过");Divider()
          fact("插件状态","\(plugins.filter{$0.selected?.reason.isEmpty == true}.count) 个可用 · \(plugins.filter{$0.selected?.reason.isEmpty == false}.count) 个受限")
        }.padding(.horizontal,20).background(store.themeSurface)
      } else if status?.state == "outdated" && !busy {
        VStack(spacing: 0) {
          fact("检测结果", "所选引擎不满足兼容基线"); Divider()
          fact("现有环境", "保留"); Divider()
          fact("建议方式", "准备独立的新环境，再切换")
        }.padding(.horizontal,20).background(store.themeSurface)
      } else if !busy {
        VStack(alignment:.leading,spacing:24) {
          Text("启用时会发生什么").font(.headline.weight(.semibold))
          Text("1  检查本机是否已有完整、受支持的兼容环境。")
          Text("2  满足要求时直接复用；缺失组件时自动下载并验证。")
          Text("3  准备完成后允许安装兼容插件，插件仍可单独开关。")
        }.font(.body).padding(.horizontal,20)
      }
      if !error.isEmpty && error != fault {Label(extensionReason(error),systemImage:"exclamationmark.triangle").foregroundStyle(.orange).textSelection(.enabled)}
      DisclosureGroup("选择引擎与诊断信息") {
        VStack(alignment:.leading,spacing:12) {
          HStack {TextField("Node 路径（留空自动检测，缺失时下载）",text:$node).textFieldStyle(.roundedBorder).accessibilityIdentifier("compat.node");Button("选择…"){chooseNode()}}.disabled(busy)
          Text("检查系统和 Homebrew 的已安装引擎。缺失时下载固定版本到本应用目录；版本不符时先展示兼容风险。系统引擎不会被替换。").font(.caption).foregroundStyle(.secondary)
          if let fault { Text(fault).font(.caption.monospaced()).textSelection(.enabled) }
          if let status,status.generation>0 {LabeledContent("环境代次",value:String(status.generation)).font(.caption)}
        }.padding(.top,12)
      }
      if !busy { HStack {
        if status?.healthy == true {
          Button("审核切换…") {
            if !node.isEmpty && node != status?.node { reviewEngine() }
            else if chooseNode() { reviewEngine() }
          }
        }
        Button("切换记录") { loadEngineHistory() }.accessibilityIdentifier("compat.transition.history")
        if fault != nil { Button("取消启用") { disable() } }
        Spacer()
        if status?.healthy == true {Button("浏览 DSH 插件"){shop=true}.buttonStyle(.borderedProminent)}
        else {Button(fault != nil ? "重试准备" : status?.state == "outdated" ? "查看升级风险…" : status?.enabled == true ? "检测并恢复":"开启并准备兼容环境"){if status?.state == "outdated" {showUpgrade=true}else{inspect()}}.buttonStyle(.borderedProminent).disabled(busy).accessibilityIdentifier("compat.prepare")}
      } }
      Text("每个插件仍单独检查接口、依赖和界面能力；不兼容的包会显示原因。").font(.caption).foregroundStyle(.secondary)
    }
      }
    }.onAppear {
      reload()
      if let catalogAssetDigest { reviewEngine(assetDigest:catalogAssetDigest) }
    }.onDisappear{cancel?.cancel()}
      .onChange(of:store.pluginFaultNotice){_,_ in reload()}
      .onChange(of:store.identityEpoch){_,_ in cancel?.cancel();cancel=nil;status=nil;plugins=[];node="";busy=false;phase="";error="";upgradeFailure=nil;detected=nil;showUpgrade=false;preparingUpgrade=false;shop=false;engineReview=nil;engineHistory=nil;reload()}
      .sheet(item: $engineHistory) { history in engineHistoryView(history.receipts).settingsSheetSurface(store) }
      .sheet(isPresented:$shop,onDismiss:reload) {
        VStack {HStack {Text("插件商城").font(.title2);Spacer();Button("完成"){shop=false}};ScrollView {CatalogView(initialKind:"plugin",closeMarketplace:{shop=false})}}.padding(26).frame(width:950,height:680)
      }
  }
  private func engineReviewView(_ plan: CompatibilityEnginePlan) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(plan.rollback == nil ? "审核兼容引擎切换" : "审核恢复此前引擎").font(.title3.weight(.semibold))
      fact("当前引擎", plan.current.path)
      Text(plan.current.sha256).font(.caption.monospaced()).textSelection(.enabled)
      fact("当前兼容基线", plan.current.baseline)
      fact("目标引擎", plan.target.path)
      Text(plan.target.sha256).font(.caption.monospaced()).textSelection(.enabled)
      fact("目标兼容基线", plan.target.baseline)
      if plan.current.assets != plan.target.assets {
        fact("当前资产", plan.current.assets)
        fact("目标资产", plan.target.assets)
      }
      Text("当前资产清单 " + plan.current.assetSha256).font(.caption.monospaced()).textSelection(.enabled)
      Text("目标资产清单 " + plan.target.assetSha256).font(.caption.monospaced()).textSelection(.enabled)
      if let workerProfile = plan.workerProfile {
        fact("复制到独立环境的资料文件", "\(workerProfile.files.count) 项")
      }
      if let restore = plan.restoreClientStorage, !restore.isEmpty {
        Text("将恢复这些插件的客户端资料，保留当前资料供再次回退。").foregroundStyle(.secondary)
        ForEach(restore) { data in fact(data.package, data.sha256 == nil ? "恢复为未写入" : data.source) }
      } else if let storage = plan.clientStorage, !storage.isEmpty {
        fact("保留供回退的客户端资料", "\(storage.count) 个插件")
      }
      if plan.affected.isEmpty { Text("当前没有需暂停的 DSH 插件。").foregroundStyle(.secondary) }
      else {
        Text("下列插件将在切换后停用。已保存的版本和配置可用于重新启用。")
          .foregroundStyle(.secondary)
        ForEach(plan.affected) { plugin in fact(plugin.package, plugin.version) }
      }
      HStack {
        Button("取消") { engineReview = nil }
        Spacer()
        Button(plan.rollback == nil ? "确认切换" : "确认恢复") { switchEngine(plan) }
          .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.transition.confirm")
      }
    }
  }

  private func engineHistoryView(_ receipts: [CompatibilityEngineReceipt]) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("兼容引擎切换记录").font(.title2)
      if receipts.isEmpty { Text("暂无切换记录").foregroundStyle(.secondary) }
      ScrollView {
        VStack(alignment: .leading) {
          ForEach(receipts) { receipt in
            VStack(alignment: .leading, spacing: 6) {
              Text(receipt.label).font(.headline)
              Text(receipt.plan.current.path + " → " + receipt.plan.target.path)
                .font(.caption).textSelection(.enabled)
              Text("原资产清单 " + receipt.plan.current.assetSha256)
                .font(.caption.monospaced()).textSelection(.enabled)
              Text("目标资产清单 " + receipt.plan.target.assetSha256)
                .font(.caption.monospaced()).textSelection(.enabled)
              if let previousEngineStatus = receipt.previousEngineStatus {
                Text(previousEngineStatus).foregroundStyle(.secondary)
              }
              if !receipt.error.isEmpty { Text(extensionReason(receipt.error)).foregroundStyle(.secondary) }
              if receipt.rollbackAvailable {
                Button("恢复此前引擎…") {
                  engineHistory = nil
                  reviewEngine(rollback: receipt.id)
                }
              } else if receipt.state == "published" {
                Text("当前无法通过此记录恢复").foregroundStyle(.secondary)
              }
              Divider()
            }.frame(maxWidth: .infinity, alignment: .leading)
          }
        }
      }
      HStack { Spacer(); Button("完成") { engineHistory = nil } }
    }.padding(24).frame(width: 680, height: 460)
  }

  private func loadEngineHistory() {
    store.extensionRequest(["op": "compat.transitions"], as: [CompatibilityEngineReceipt].self) { result in
      if let receipts = result.data, result.ok {
        engineHistory = EngineHistory(receipts: receipts)
      } else { error = result.error ?? "compatibility_transition_history_unavailable" }
    }
  }

  private func reviewEngine(rollback: Int64? = nil, assetDigest:String? = nil) {
    guard !busy else { return }
    var request: [String: Any] = ["op": "compat.plan"]
    if let rollback { request["rollback"] = rollback }
    else if let assetDigest { request["assetDigest"] = assetDigest }
    else { request["node"] = node }
    busy = true
    error = ""
    store.extensionRequest(request, as: CompatibilityEnginePlan.self) { reply in
      busy = false
      if reply.ok, let plan = reply.data { engineReview = plan }
      else { error = reply.error ?? "compatibility_candidate_identity_unavailable" }
    }
  }

  private func switchEngine(_ plan: CompatibilityEnginePlan) {
    engineReview = nil
    busy = true
    error = ""
    phase = "probing"
    seenPhases = ["probing"]
    preparingUpgrade = true
    let box = Callbacks()
    cancel = box
    store.extensionRequest(plan.confirmation, as: CompatibilityStatus.self, cancel: box, event: { text in
      phase = text
      if !seenPhases.contains(text) { seenPhases.append(text) }
    }) { result in
      cancel = nil
      busy = false
      preparingUpgrade = false
      if result.ok, let updated = result.data {
        status = updated
        node = updated.node
        store.refreshThemes()
      } else if result.error != "cancelled" { error = result.error ?? "compatibility_prepare_failed" }
      reload()
    }
  }
  private func notice(_ title: String, _ detail: String, tint: Color) -> some View {
    VStack(alignment:.leading,spacing:8) {
      Text(title).font(.headline).foregroundStyle(tint)
      Text(detail).foregroundStyle(.secondary).textSelection(.enabled)
    }.frame(maxWidth:.infinity,alignment:.leading).padding(20)
      .background(tint.opacity(0.08),in:RoundedRectangle(cornerRadius:12))
  }
  private func fact(_ title:String,_ value:String)->some View {
    HStack(spacing:24) {Text(title).font(.body.weight(.medium));Spacer();Text(value).font(.body).foregroundStyle(.secondary).lineLimit(2).textSelection(.enabled)}.frame(minHeight:65)
  }
  private func reload(){store.extensionRequest(["op":"compat.status"],as:CompatibilityStatus.self){r in status=r.data;if let status,node.isEmpty{node=status.node};if let error=r.error{self.error=error}};store.extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self){r in plugins=(r.data ?? []).filter{$0.selected?.manifest.engines.host == "node-dsh"}}}
  private func inspect() {
    guard !busy else { return }
    if let status, status.healthy, !node.isEmpty, node != status.node { reviewEngine(); return }
    busy = true; preparingUpgrade = false; error = ""; phase = "probing"; seenPhases = ["probing"]
    received = 0; total = 0
    let box = Callbacks(); cancel = box
    store.extensionRequest(["op":"compat.detect", "node":node], as:CompatibilityDetection.self, cancel:box) { reply in
      busy = false; cancel = nil
      if reply.ok, let candidate = reply.data {
        switch candidate.action {
        case "reuse": detected = candidate
        case "download": prepare(false)
        case "outdated": if status?.healthy == true { showUpgrade = true }; reload()
        default: error = "compatibility_prepare_failed"
        }
      } else {
        error = reply.error == "cancelled" ? "" : reply.error ?? "compatibility_prepare_failed"
        reload()
      }
    }
  }
  private func prepare(_ confirmed:Bool){
    busy=true;downloadPaused=false;preparingUpgrade=confirmed;error="";phase="probing";seenPhases=["probing"];received=0;total=0;let box=Callbacks();cancel=box
    store.extensionRequest(["op":"compat.enable","node":node,"confirmUpgrade":confirmed],as:CompatibilityStatus.self,cancel:box,event:{text in if let data=text.data(using:.utf8),let value=(try? JSONSerialization.jsonObject(with:data)) as? [String:Int64]{received=value["received"] ?? 0;total=value["total"] ?? 0}else if ["probing","downloading","verifying","starting"].contains(text){phase=text;if !seenPhases.contains(text){seenPhases.append(text)}}}){r in
      busy=false;cancel=nil
      if r.ok{status=r.data;error="";store.refreshThemes();reload()}
      else if r.error=="engine_upgrade_confirmation_required" || r.error=="environment_switch_confirmation_required" {showUpgrade=true;reload()}
      else {error=r.error ?? "准备未完成";if error == "cancelled" {error=""};if confirmed && !error.isEmpty {upgradeFailure=error};reload()}
    }
  }
  private func disable(){busy=true;store.extensionRequest(["op":"compat.disable"],as:CompatibilityStatus.self){r in busy=false;status=r.data;error=r.error ?? "";store.refreshThemes();reload()}}
  @discardableResult private func chooseNode()->Bool {let panel=NSOpenPanel();panel.canChooseDirectories=false;panel.canChooseFiles=true;panel.allowsMultipleSelection=false;if panel.runModal() == .OK,let url=panel.url{node=url.path;return true};return false}
  private func label(_ state:String)->String {switch state{case "outdated":return "引擎版本不匹配";case "off":return "未开启";case "stopped":return "等待恢复";case "probing":return "检测环境…";case "downloading":return "下载受支持引擎…";case "verifying":return "验证下载内容…";case "starting":return "验证兼容服务…";case "ready":return "已就绪";case "faulted":return "准备未完成";default:return state}}
}
private struct ExtensionBindingRequest {let row:ExtensionRow;let version:String}
struct ExtensionsView:View {
  var onLogs: () -> Void = {}
  @EnvironmentObject var store:WorkspaceStore
  @State private var rows:[ExtensionRow]=[]
  @State private var error="";@State private var shop=false
  @State private var contributions:[NativeContribution]=[]
  @State private var versionRow:ExtensionRow?
  @State private var switchRow:ExtensionRow?
  @State private var configurationRow:ExtensionRow?
  @State private var detailRow: ExtensionRow?
  @State private var faultRow: ExtensionRow?
  @State private var faultPolicyVisible = false
  @Environment(\.openWindow) private var openWindow
  @State private var requestedBinding:ExtensionBindingRequest?
  @State private var command:ExtensionCommandSelection?
  @State private var python:PythonStatus?;@State private var pythonPath="";@State private var busy=false
  var body:some View {
    VStack(alignment:.leading,spacing:22){
      HStack {
        Text("已下载插件").font(.headline)
        Spacer()
        Button("故障策略…") { faultPolicyVisible = true }
          .help("查看或调整插件故障策略")
          .accessibilityIdentifier("plugin.fault-policy.open")
        Button("错误日志",action:onLogs).help("查看插件错误日志")
        Menu("添加插件") {
          Button("打开插件商城"){shop=true}
          Button("从本地目录导入…",action:importLocal)
        }
      }
      if rows.isEmpty {ContentUnavailableView("本地库还没有插件",systemImage:"puzzlepiece.extension",description:Text("DSH 插件需先开启兼容环境。Python 使用独立解释器和同一 C 通信接口。"))}
      ForEach(rows){row in
        let nativeTheme = row.selected?.manifest.engines.host == "native-theme"
        GroupBox {
          VStack(alignment:.leading,spacing:12){
            HStack {
              VStack(alignment:.leading,spacing:5) {
                Text(row.selected?.manifest.displayName ?? row.package).font(.headline)
                Text(nativeTheme ? "原生主题" : (row.selected?.manifest.engines.host ?? ""))
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              if nativeTheme {
                Text("已安装").font(.caption).foregroundStyle(.secondary)
                Button("外观设置…") { store.settingsSection = "外观" }
                  .accessibilityIdentifier("plugin.appearance." + row.package)
              } else {
                Text(row.active ? "已启用" : row.enabled ? "等待重新启用" : "已停用")
                  .font(.caption).foregroundStyle(.secondary)
                Toggle("启用", isOn: Binding(get: { row.active },
                  set: { bind(row, version: row.version, enable: $0) }))
                  .toggleStyle(.switch).labelsHidden()
                  .disabled(busy || (!row.active && !(row.selected?.reason.isEmpty ?? false)))
              }
            }
            Button("兼容详情…") { detailRow = row }.accessibilityIdentifier("plugin.compat." + row.package)
            HStack {
              Button("版本 · " + (row.selected?.label ?? row.version)) { versionRow = row }
                .disabled(busy).accessibilityIdentifier("plugin.versions." + row.package)
              Spacer()
              if !nativeTheme {
                Button("配置…") { configurationRow = row }.disabled(busy || row.active)
                  .help("先停用插件，再编辑该版本的配置")
              }
              Button("更新…") { shop = true }
              Button("卸载…", role: .destructive) { uninstall(row) }.disabled(busy)
              if !nativeTheme && row.enabled && !row.active && row.selected?.reason.isEmpty == true {
                Button("重新启用") { bind(row, version: row.version, enable: true) }
              }
              if row.selected?.quarantined == true {
                Button("故障详情…") { faultRow = row }.accessibilityIdentifier("plugin.fault." + row.package)
              }
            }
            if let selected=row.selected,!selected.reason.isEmpty {Label(extensionReason(selected.reason),systemImage:"exclamationmark.circle").font(.caption).foregroundStyle(.orange)}
            if row.active && (row.selected?.manifest.client?.slots.contains("dunlin.workbench") ?? false) {Button("打开工作台…"){store.pluginPageID="react:"+row.runtimeID;store.route="plugin"}}
            if row.active && row.package=="dsh-catppuccin" {Button("主题设置…"){store.settingsSection="外观"}}
            let tools=contributions.filter{$0.plugin==row.runtimeID && $0.kind=="command" && !($0.command?.hasPrefix("route:") ?? false) && !($0.command?.hasPrefix("ws:") ?? false)}
            if !tools.isEmpty {DisclosureGroup("插件工具（\(tools.count)）") {
              VStack(alignment:.leading,spacing:8){
                Text("模型调用遵循当前聊天的工具策略，并逐次请求授权。").font(.caption).foregroundStyle(.secondary)
                ForEach(tools){item in Button(item.title ?? item.command ?? "插件工具"){command=ExtensionCommandSelection(source:row.source,package:row.package,command:item.command ?? "",title:item.title ?? row.package,version:row.version,instance:store.pluginClients.first(where:{$0.runtimeID==row.runtimeID})?.instance)}.disabled(!row.active)}
              }.padding(.vertical,8)
            }}
            let diagnostics=contributions.filter{$0.plugin==row.runtimeID && ($0.command?.hasPrefix("route:")==true || $0.command?.hasPrefix("ws:")==true)}
            if !diagnostics.isEmpty {DisclosureGroup("高级兼容诊断") {
              VStack(alignment:.leading,spacing:8){
                Text("用于开发与故障定位；执行前请检查参数和当前会话。").font(.caption).foregroundStyle(.secondary)
                ForEach(diagnostics){item in Button(item.title ?? item.command ?? "兼容接口"){command=ExtensionCommandSelection(source:row.source,package:row.package,command:item.command ?? "",title:item.title ?? row.package,version:row.version,instance:store.pluginClients.first(where:{$0.runtimeID==row.runtimeID})?.instance)}}
              }.padding(.vertical,8)
            }}
            Text("来源：\(row.source)").font(.caption2).foregroundStyle(.secondary).textSelection(.enabled)
          }.padding(12)
        }
      }
      GroupBox("受信任的宿主 Python 环境") {
        VStack(alignment:.leading,spacing:14){HStack {Text(python?.healthy == true ? "已就绪":"未开启");Spacer();if python?.healthy == true {Button("停用"){store.extensionRequest(["op":"python.disable"],as:NoData.self){r in error=r.error ?? "";reload()}}}}
          HStack {TextField("Python 3 解释器绝对路径",text:$pythonPath).textFieldStyle(.roundedBorder);Button("选择…"){let p=NSOpenPanel();p.canChooseDirectories=false;if p.runModal() == .OK,let u=p.url{pythonPath=u.path}};Button("验证并开启"){configurePython()}.disabled(pythonPath.isEmpty||busy)}
          Text("受信任的插件以当前系统用户运行，可访问该用户的文件与网络。沙箱插件使用应用内置的离线 Python 环境，独立启用。").font(.caption).foregroundStyle(.secondary)
        }.padding(12)
      }
      if busy {ProgressView()}
      if !error.isEmpty{Text(extensionReason(error)).foregroundStyle(.red).textSelection(.enabled)}
    }.onAppear(perform:reload).onChange(of:store.pluginFaultNotice){_,_ in reload()}.onChange(of:store.identityEpoch){_,_ in rows=[];contributions=[];command=nil;requestedBinding=nil;configurationRow=nil;detailRow=nil;faultRow=nil;faultPolicyVisible=false;versionRow=nil;switchRow=nil;python=nil;pythonPath="";reload()}
      .sheet(isPresented:$shop,onDismiss:reload){VStack {HStack{Text("插件商城").font(.title2);Spacer();Button("完成"){shop=false}};ScrollView{CatalogView(initialKind:"plugin",closeMarketplace:{shop=false})}}.padding(26).frame(width:950,height:680)}
      .sheet(isPresented:$faultPolicyVisible) {
        PluginFaultPolicySheet().id(store.identityEpoch).settingsSheetSurface(store)
      }
      .sheet(item:$command,onDismiss:reload){selection in ExtensionCommandSheet(selection:selection)}
      .sheet(item:$faultRow,onDismiss:reload) { row in
        PluginFaultDetail(row:row,close:{faultRow=nil})
      }
      .sheet(item: $detailRow) { row in
        if let current = rows.first(where: { $0.id == row.id }) {
          PluginCompatibilityDetail(row: current, contributions: contributions.filter { $0.plugin == current.runtimeID },
            close: { detailRow = nil }, openSurface: { client, chat in
              detailRow = nil
              if client.slots?.contains("dunlin.workbench") == true {
                store.pluginPageID = "react:" + client.runtimeID
                store.route = "plugin"
              } else if let chat { guard store.openChat(chat) else { return } }
              openWindow(id: "workspace")
            })
        } else { ContentUnavailableView("插件已移除", systemImage: "puzzlepiece.extension") }
      }
      .sheet(item:$versionRow) { row in
        VStack(alignment: .leading, spacing: 18) {
          Text((row.selected?.manifest.displayName ?? row.package) + " · 版本").font(.title2.weight(.semibold))
          Text("当前范围：" + (store.currentIdentity?.name ?? "") + "的插件").foregroundStyle(.secondary)
          ScrollView {
            VStack(spacing: 0) {
              ForEach(row.versions) { candidate in
                HStack {
                  VStack(alignment: .leading, spacing: 4) {
                    Text(candidate.label).font(.headline)
                    Text(candidate.reason.isEmpty ? "已下载" : extensionReason(candidate.reason)).foregroundStyle(.secondary)
                  }
                  Spacer()
                  if row.version == candidate.version { Text("当前版本").foregroundStyle(.secondary) }
                  else {
                    Button("使用此版本") {
                      versionRow=nil
                      bind(row,version:candidate.version,enable:row.active)
                    }.disabled(candidate.quarantined || !candidate.reason.isEmpty)
                      .accessibilityIdentifier("plugin.use." + candidate.version)
                  }
                }.padding(.vertical,12)
                Divider()
              }
            }
          }
          HStack {
            Button("查看可用更新…") {versionRow=nil;DispatchQueue.main.async {shop=true}}
            Button("切换记录…") {versionRow=nil;DispatchQueue.main.async {switchRow=row}}
            Spacer()
            Button("完成") {versionRow=nil}
          }
        }.padding(28).frame(width:620,height:420)
      }
      .sheet(item:$switchRow,onDismiss:reload){row in
        ExtensionSwitchHistory(row:row,close:{switchRow=nil})
      }
      .sheet(item:$configurationRow,onDismiss:reload){row in PluginConfigurationSheet(row:row)}
      .alert("启用插件？",isPresented:Binding(get:{requestedBinding != nil},set:{if !$0 {requestedBinding=nil}}),presenting:requestedBinding){request in
        Button("信任并启用"){bind(request.row,version:request.version,enable:true,confirmed:true)}
        Button("取消",role:.cancel){requestedBinding=nil}
      } message:{request in
        let manifest = request.row.versions.first { $0.version == request.version }?.manifest
        Text("\(request.row.package) · \(request.version)\n\(extensionEnablePermissionDescription(manifest))")
      }
  }
  private func reload(){reloadContributions();store.extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self){r in rows=r.data ?? [];if let error=r.error{self.error=error}};store.extensionRequest(["op":"python.status"],as:PythonStatus.self){r in python=r.data;if let p=r.data,!p.executable.isEmpty{pythonPath=p.executable}}}
  private func reloadContributions(){store.refreshPluginPages();store.extensionRequest(["op":"extensions.contributions"],as:[NativeContribution].self){r in contributions=r.data ?? []}}
  private func importLocal(){let p=NSOpenPanel();p.canChooseDirectories=true;p.canChooseFiles=false;p.allowsMultipleSelection=false;guard p.runModal() == .OK,let url=p.url else{return};store.extensionRequest(["op":"extensions.import","path":url.path],as:[ExtensionRow].self){r in if r.ok {rows=r.data ?? [];error=""}else{error=r.error ?? "导入失败"}}}
  private func configurePython(){busy=true;store.extensionRequest(["op":"python.configure","executable":pythonPath],as:NoData.self){r in busy=false;error=r.error ?? "";reload()}}
  private func uninstall(_ row:ExtensionRow){
    let alert=NSAlert();alert.messageText="卸载“\(row.selected?.manifest.displayName ?? row.package)”？";alert.informativeText="将停用插件并移除所有已下载版本的安装记录及配置。历史错误与执行记录保留；插件已产生的外部效果需要单独处理。";alert.addButton(withTitle:"卸载");alert.addButton(withTitle:"取消");alert.buttons[0].keyEquivalent="";guard alert.runModal() == .alertFirstButtonReturn else{return}
    busy=true;store.extensionRequest(["op":"extensions.uninstall","source":row.source,"package":row.package],as:[ExtensionRow].self){r in busy=false;error=r.error ?? "";reload();store.refreshThemes();store.refreshPluginPages()}
  }
  private func bind(_ row:ExtensionRow,version:String,enable:Bool,confirmed:Bool=false){
    if enable,!confirmed,let selected=row.versions.first(where:{$0.version==version}),selected.manifest.engines.host != "native-theme" {
      requestedBinding=ExtensionBindingRequest(row:row,version:version);return
    }
    busy=true;store.extensionRequest(["op":"extensions.bind","source":row.source,"package":row.package,"version":version,"enabled":enable,"acceptHostPermissions":enable],as:[ExtensionRow].self){r in busy=false;if r.ok {rows=r.data ?? [];error=""}else{error=r.error ?? "操作失败";reload()};reloadContributions();store.refreshThemes()}
  }
}

private struct PluginFaultPolicy: Decodable {
  let revision: Int
  let isolateNetworkFailure: Bool
  let isolateRateLimit: Bool
}

private struct PluginFaultPolicySheet: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var policy: PluginFaultPolicy?
  @State private var isolateNetworkFailure = false
  @State private var isolateRateLimit = false
  @State private var busy = false
  @State private var saved = false
  @State private var error: String?

  private var dirty: Bool {
    guard let policy else { return false }
    return isolateNetworkFailure != policy.isolateNetworkFailure || isolateRateLimit != policy.isolateRateLimit
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("插件故障策略").font(.title2.weight(.semibold))
      Text("策略适用于当前身份的插件调用。协议或完整性故障仍会触发隔离。")
        .foregroundStyle(.secondary)
      GroupBox {
        VStack(alignment: .leading, spacing: 12) {
          Toggle("网络连接失败或超时时隔离插件", isOn: $isolateNetworkFailure)
            .accessibilityIdentifier("plugin.fault-policy.network")
          Toggle("服务明确限流时隔离插件", isOn: $isolateRateLimit)
            .accessibilityIdentifier("plugin.fault-policy.rate-limit")
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(8)
      }
      .disabled(busy || policy == nil)
      if let error {
        Text(extensionReason(error)).foregroundStyle(.red)
          .accessibilityIdentifier("plugin.fault-policy.status")
      } else if saved && !dirty {
        Text("已保存故障策略").foregroundStyle(.secondary)
          .accessibilityIdentifier("plugin.fault-policy.status")
      }
      HStack {
        Button("重新读取", action: load)
          .disabled(busy)
          .accessibilityIdentifier("plugin.fault-policy.reload")
        if busy { ProgressView().controlSize(.small) }
        Spacer()
        SheetDismissButton("完成", dismiss: dismiss)
          .disabled(busy)
          .accessibilityIdentifier("plugin.fault-policy.close")
        Button("保存", action: save)
          .buttonStyle(.borderedProminent)
          .disabled(busy || !dirty)
          .accessibilityIdentifier("plugin.fault-policy.save")
      }
    }
    .padding(24)
    .frame(width: 490)
    .interactiveDismissDisabled(busy)
    .onAppear(perform: load)
  }

  private func accept(_ value: PluginFaultPolicy) {
    policy = value
    isolateNetworkFailure = value.isolateNetworkFailure
    isolateRateLimit = value.isolateRateLimit
  }

  private func load() {
    guard !busy else { return }
    guard store.handle != nil else {
      policy = nil
      error = "extension_fault_policy_unavailable"
      return
    }
    busy = true
    saved = false
    error = nil
    store.extensionRequest(["op":"extensions.faultPolicy.get"], as: PluginFaultPolicy.self) { reply in
      busy = false
      if reply.ok, let value = reply.data {
        accept(value)
      } else {
        policy = nil
        error = reply.error ?? "extension_fault_policy_unavailable"
      }
    }
  }

  private func save() {
    guard !busy, dirty, let policy else { return }
    guard store.handle != nil else {
      error = "extension_fault_policy_unavailable"
      return
    }
    busy = true
    saved = false
    error = nil
    store.extensionRequest([
      "op":"extensions.faultPolicy.set",
      "expectedRevision":policy.revision,
      "isolateNetworkFailure":isolateNetworkFailure,
      "isolateRateLimit":isolateRateLimit,
    ], as: PluginFaultPolicy.self) { reply in
      busy = false
      if reply.ok, let value = reply.data {
        accept(value)
        saved = true
      } else {
        if reply.error == "extension_fault_policy_changed" { self.policy = nil }
        error = reply.error ?? "extension_fault_policy_unavailable"
      }
    }
  }
}

private struct ExtensionSwitchHistory:View {
  @EnvironmentObject var store:WorkspaceStore
  let row:ExtensionRow
  let close:()->Void
  @State private var records:[ExtensionSwitchReceipt]=[]
  @State private var confirmation:ExtensionSwitchReceipt?
  @State private var error=""
  @State private var busy=false

  var body:some View {
    VStack(alignment:.leading,spacing:14) {
      Text((row.selected?.manifest.displayName ?? row.package) + " · 版本切换").font(.title2)
      if records.isEmpty && !busy && error.isEmpty {Text("暂无已启用版本的切换记录。").foregroundStyle(.secondary)}
      ScrollView {
        VStack(alignment:.leading,spacing:14) {
          ForEach(records){record in
            VStack(alignment:.leading,spacing:5) {
              HStack {
                Text("\(record.previousVersion) → \(record.targetVersion) · \(status(record.outcome))").font(.headline)
                Spacer()
                Text(Date(timeIntervalSince1970:Double(record.created)),format:.dateTime.month().day().hour().minute())
                  .font(.caption).foregroundStyle(.secondary)
              }
              Text("停止旧版本：\(status(record.previousDispose)) · 启动新版本：\(status(record.targetActivate))")
              Text("\(record.previousDigest.prefix(12)) → \(record.targetDigest.prefix(12))")
                .font(.system(.caption,design:.monospaced))
                .help("旧版本摘要 \(record.previousDigest)\n新版本摘要 \(record.targetDigest)")
              if !record.error.isEmpty {Text(extensionReason(record.error)).foregroundStyle(.secondary)}
              if record.rollback != "none" {
                Text("恢复此前版本：\(status(record.rollback))").foregroundStyle(.secondary)
              }
              if record.rollbackAvailable {
                Button("恢复 \(record.previousVersion)…"){confirmation=record}.disabled(busy)
              }
              if let rollbackDataError = record.rollbackDataError {
                Text(extensionReason(rollbackDataError)).foregroundStyle(.secondary)
                  .accessibilityIdentifier("plugin.switch.rollback-data-error")
              }
            }
            Divider()
          }
        }.frame(maxWidth:.infinity,alignment:.leading)
      }
      if busy {ProgressView()}
      if !error.isEmpty {Text(error).foregroundStyle(.red)}
      HStack {Spacer();Button("完成",action:close).disabled(busy)}
    }.padding(24).frame(width:610,height:440)
      .onAppear(perform:load)
      .alert("恢复此前版本？",isPresented:Binding(get:{confirmation != nil},set:{if !$0{confirmation=nil}}),presenting:confirmation){record in
        Button("确认恢复"){rollback(record)}
        Button("取消",role:.cancel){confirmation=nil}
      } message:{record in
        Text("将启动 \(record.previousVersion) 和与切换记录一致的配置。系统会重新检查该版本及其依赖。")
      }
  }

  private func status(_ code:String)->String {
    switch code {
    case "reported":return "已确认"
    case "committed":return "已切换"
    case "reported_failure","failed":return "失败"
    case "not_started":return "未开始"
    case "unknown":return "结果待核对"
    case "running":return "等待结算"
    default:return code
    }
  }
  private func request(_ op:String)->[String:Any]{
    ["op":op,"source":row.source,"package":row.package]
  }
  private func load(){
    busy=true
    store.extensionRequest(request("extensions.switches"),as:[ExtensionSwitchReceipt].self){reply in
      busy=false
      if let data=reply.data {records=data}
      else if let code=reply.error {error=extensionReason(code)}
    }
  }
  private func rollback(_ record:ExtensionSwitchReceipt){
    confirmation=nil
    busy=true
    var body=request("extensions.switchRollback")
    body["transition"]=record.id
    body["acceptHostPermissions"]=true
    store.extensionRequest(body,as:[ExtensionRow].self){reply in
      error=reply.error.map(extensionReason) ?? ""
      load()
    }
  }
}
func extensionReason(_ code:String)->String {
  switch code {
  case "extension_switch_audit_unavailable":return "未能保存切换记录，尚未启动目标版本。"
  case "extension_switch_finalization_failed","lifecycle_finalization_failed":return "切换结算失败，请先核对实际结果。"
  case "extension_rollback_unavailable":return "此前版本或配置已变化，当前记录无法恢复。"
  case "extension_client_data_incompatible":return "已保存的插件数据格式与此版本不兼容。"
  case "extension_client_data_unknown":return "无法确认已保存插件数据的格式。已保留数据。"
  case "extension_client_data_unavailable":return "暂时无法核对已保存的插件数据。"
  case "extension_rollback_audit_unavailable":return "未能保存恢复记录，尚未启动此前版本。"
  case "extension_rollback_finalization_failed":return "恢复操作未能结算，请先核对实际结果。"
  case "dsh_environment_not_ready":return "DSH 兼容环境尚未就绪，请先手动开启"
  case "python_environment_not_ready":return "需要先配置并验证 Python 环境"
  case "unresolved_extension_effect_unknown":return "存在结果未确认的插件调用，请先核对外部效果；此版本继续停用"
  case "extension_quarantined","plugin_unhandled_error":return "插件异常，已主动停用并记录日志"
  case "extension_network_unavailable":return "插件暂时无法连接网络。"
  case "extension_network_timeout":return "插件网络请求超时。"
  case "extension_rate_limited":return "插件服务正在限流。"
  case "extension_cancelled":return "插件操作已取消。"
  case "extension_policy_disabled":return "插件已按故障策略停用，请查看错误日志。"
  case "extension_fault_policy_changed":return "故障策略已变化，请重新读取后再保存。"
  case "extension_fault_policy_unavailable":return "暂时无法读取或保存故障策略。"
  case "live_settings_apply_failed":return "插件设置已保存，但应用失败。请核对设置和故障记录。"
  case "settings_finalization_failed":return "插件设置的执行结果未能确认。请核对设置和故障记录。"
  case "terminal_owner_audit_failed":return "插件终端归属记录保存失败。请核对终端效果和故障记录。"
  case "invocation_finalization_failed":return "插件调用的执行结果未能确认。请核对实际效果和故障记录。"
  case "extension_integrity_failed","unsafe_extension_directory":return "插件内容不完整或包含不受支持的链接、路径或超限文件"
  case "extension_recovery_trial_cleanup_failed":return "沙箱试启动的临时文件清理失败，插件继续隔离。"
  case "extension_recovery_trial_unavailable":return "隔离试启动暂不可用，插件继续隔离。"
  case "trusted_python_recovery_environment_unavailable":return "当前可信 Python 解释器没有匹配的隔离试启动环境，插件继续保持隔离。"
  case "extension_recovery_trial_failed":return "插件在隔离环境中未能启动或确认停用，继续保持隔离。"
  case "extension_recovery_review_changed","extension_recovery_generation_changed":return "隔离试启动后，宿主、插件或配置已变化，请重新检查。"
  case "extension_recovery_review_required":return "请先在当前兼容环境重新检查此插件版本。"
  case "extension_workers_still_open":return "仍有后台任务正在使用插件服务，请等任务结束后再退出。"
  case "extension_shutdown_admission_failed":return "无法启动插件停止流程，请检查插件状态和故障记录。"
  case "extension_shutdown_not_confirmed":return "未能确认插件已安全停止，请检查插件故障记录后重试。"
  case "engine_upgrade_confirmation_required":return "需要确认独立环境版本变更"
  case "compatibility_prepare_failed":return "准备未完成，请检查兼容环境后重试"
  case "compatibility_switch_review_required":return "请先审核当前引擎、目标引擎和受影响插件"
  case "compatibility_switch_plan_changed":return "引擎或插件状态已变化，请重新审核"
  case "compatibility_storage_checkpoint_failed","compatibility_storage_review_unavailable":return "无法保存切换前的插件资料，当前环境仍可使用"
  case "compatibility_storage_recovery_unavailable":return "无法验证此前的插件客户端资料"
  case "compatibility_profile_unsupported":return "兼容环境包含无法迁移的资料，请保留原环境"
  case "compatibility_profile_stage_failed","compatibility_profile_changed":return "无法确认候选资料与审核一致，当前环境仍可使用"
  case "compatibility_profile_recovery_unavailable","compatibility_profile_unavailable":return "无法验证已保留的兼容环境资料"
  case "compatibility_current_engine_changed","compatibility_saved_identity_changed":return "已选引擎或兼容资产的内容发生变化"
  case "compatibility_candidate_identity_unavailable","compatibility_candidate_identity_changed":return "无法验证所选引擎的路径与内容"
  case "compatibility_engine_already_selected":return "已在使用所选引擎"
  case "compatibility_asset_release_unavailable":return "所选资产的来源已停用，或版本已撤回"
  case "compatibility_engine_not_running":return "请先开启 DSH 兼容环境"
  case "compatibility_rollback_unavailable":return "此前引擎已不可用，或已有更新的切换记录"
  case "compatibility_transition_unknown":return "切换还需核对。请查看切换记录。"
  case "compatibility_transition_interrupted":return "切换在结算前中断，请核对当前环境和插件状态。"
  case "compatibility_preparation_interrupted":return "候选环境准备中断，已取消此次切换。"
  case "compatibility_switch_receipt_unavailable":return "未能写入切换记录，请核对当前环境状态。"
  case "compatibility_transition_history_unavailable":return "暂时无法读取切换记录"

  case "engine_archive_invalid":return "下载的组件无法解包，请重新下载"
  case "compatibility_assets_invalid","compatibility_assets_missing":return "兼容组件完整性检查未通过，请重新构建或安装客户端"
  case "runtime_directory_unavailable","compatibility_directory_unavailable":return "无法使用兼容环境目录，请检查目录类型与访问权限后重试"
  case "engine_staging_failed","download_staging_failed":return "无法准备临时文件，请检查磁盘空间与访问权限后重试"
  case "engine_download_or_digest_failed":return "引擎下载或摘要校验失败，原环境保留"
  case "compatibility_handshake_failed","compatibility_version_mismatch":return "候选兼容环境未通过启动检查"
  case "client_surface_failed":return "插件界面发生错误，已停用并记录日志"
  case "host_exited":return "插件运行进程已退出，相关插件已停用；请查看错误日志"
  case "extension_configuration_requires_disable":return "请先停用插件，再编辑配置"
  case "extension_configuration_changed":return "配置已在其他操作中改变，请重新读取"
  case "extension_version_changed":return "插件版本已改变，未执行旧版本的调用"
  case "extension_chat_workspace_unavailable":return "当前聊天工作区不可用，请先检查项目目录"
  case "native_helper_context_budget_exceeded":return "任务说明超过此模型的上下文预算，请缩短说明或选择窗口更大的模型"
  case "native_helper_model_or_effort_invalid":return "标题模型或推理档位已不可用，请重新选择已配置的模型"
  case "native_helper_request_invalid":return "标题任务的模型、说明或所属会话无效，请重新打开任务编辑界面"
  case "native_effect_receipt_unknown","helper_handoff_receipt_unknown":return "本次插件操作的结果未能确认，已停用相关插件并保留日志。请核对实际结果，系统不会自动重试"
  case "environment_shutdown_receipt_unknown","environment_job_revocation_unknown":return "兼容环境关闭后的记录未能确认，相关插件已停用并保留日志。请先检查，系统不会自动重试原操作"
  case "invalid_extension_configuration":return "插件配置必须是有效的 JSON 对象，最大 32 KiB"
  case "extension_client_unsupported":return "此插件使用的界面插槽尚不兼容"
  case "extension_client_invalid":return "插件界面入口声明无效"
  case "extension_activation_failed":return "插件激活失败，已停用并保留错误记录"
  case "dsh_version_unsupported","extension_service_unsupported","extension_host_unsupported":return "此插件需要的宿主或服务尚不兼容"
  case "extension_effect_unknown":return "插件执行结果未知，已隔离宿主；请核对外部效果，系统不会自动重试"
  case "immutable_extension_version_changed":return "相同版本的插件内容已改变，请使用新版本号"
  default:return catalogReason(code)
  }
}

private struct PluginConfiguration:Decodable {let config:JSONValue;let hash:String;let active:Bool}
private struct PluginConfigurationSheet:View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let row:ExtensionRow
  @State private var text="{}"
  @State private var hash=""
  @State private var error=""
  @State private var busy=false
  var body:some View {
    VStack(alignment:.leading,spacing:16){
      Text("插件配置").font(.title2.bold())
      Text("\(row.selected?.manifest.displayName ?? row.package) · \(row.selected?.label ?? row.version)").foregroundStyle(.secondary)
      Text("配置按版本保存在当前身份的本地数据目录。保存不会启用插件；启用时由插件校验具体设置。").font(.callout).foregroundStyle(.secondary)
      TextEditor(text:$text).font(.system(.body, design: .monospaced)).frame(minHeight:300).border(.quaternary).disabled(busy)
      if !error.isEmpty {Text(error).foregroundStyle(.red).textSelection(.enabled)}
      HStack{Button("重新读取",action:load).disabled(busy);Spacer();SheetDismissButton("取消", dismiss: dismiss).disabled(busy);Button("保存",action:save).buttonStyle(.borderedProminent).disabled(busy || hash.isEmpty)}
    }.padding(26).frame(width:720,height:520).onAppear(perform:load).onChange(of:store.identityEpoch){_,_ in dismiss()}
  }
  private func reference(_ op:String)->[String:Any]{["op":op,"source":row.source,"package":row.package,"version":row.version]}
  private func load(){busy=true;store.extensionRequest(reference("extensions.config.get"),as:PluginConfiguration.self){r in busy=false;if r.ok,let value=r.data {text=value.config.formatted;hash=value.hash;error=value.active ? "请先停用插件。":""}else{hash="";error=extensionReason(r.error ?? "配置读取失败")}}}
  private func save(){
    guard text.utf8.count<=32768,let bytes=text.data(using:.utf8),let config=(try? JSONSerialization.jsonObject(with:bytes)) as? [String:Any] else{error="请输入有效 JSON 对象，最大 32 KiB。";return}
    var body=reference("extensions.config.save");body["config"]=config;body["expectedHash"]=hash;busy=true
    store.extensionRequest(body,as:PluginConfiguration.self){r in busy=false;if r.ok{dismiss()}else{error=extensionReason(r.error ?? "配置保存失败")}}
  }
}

struct PluginCompatibilityDetail: View {
  @EnvironmentObject var store: WorkspaceStore
  let row: ExtensionRow
  let contributions: [NativeContribution]
  let close: () -> Void
  let openSurface: (PluginClient, String?) -> Void

  var body: some View {
    let manifest = row.selected?.manifest
    let slots = manifest?.client?.slots ?? []
    let client = store.pluginClients.first { $0.runtimeID == row.runtimeID && $0.source == row.source && $0.version == row.version }
    let chat = store.selected ?? store.chats.first { !$0.archived }?.id
    VStack(alignment: .leading, spacing: 18) {
      Text("插件兼容详情").font(.title2.bold())
      Text([manifest?.displayName == row.package ? nil : manifest?.displayName, row.package, row.version].compactMap { $0 }.joined(separator: " · ")).foregroundStyle(.secondary)
      Label(row.active ? "插件正在运行" : row.selected?.reason.isEmpty == false ? extensionReason(row.selected?.reason ?? "") : "已停用",
            systemImage: row.active ? "checkmark.circle" : "info.circle")
        .padding(16).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          GroupBox("界面贡献") {
            VStack(alignment: .leading, spacing: 8) {
              if slots.isEmpty { Text("此版本没有声明客户端插槽。").foregroundStyle(.secondary) }
              ForEach(slots, id: \.self) { slot in Text(slot).font(.system(.body, design: .monospaced)) }
              if slots.contains("conversation.chat.reasoning.body") {
                Text("展开已保存的公开推理时加载扩展。翻译由该插件的服务提供，可以随时切回原文。").foregroundStyle(.secondary)
              }
              ForEach(contributions.filter { ["sidebar","settings","theme"].contains($0.kind) }) { entry in
                Text([entry.kind, entry.title ?? entry.name ?? entry.id].joined(separator: " · "))
              }
            }.frame(maxWidth: .infinity, alignment: .leading).padding(10)
          }
          GroupBox("运行条件") {
            VStack(alignment: .leading, spacing: 8) {
              LabeledContent("宿主", value: manifest?.engines.host ?? "未声明")
              if let baseline = manifest?.engines.dsh { LabeledContent("DSH 基线", value: baseline) }
              if let capabilities = manifest?.capabilities, !capabilities.isEmpty {
                LabeledContent("申请能力", value: capabilities.joined(separator: "、"))
              }
              if let reason = row.selected?.reason, !reason.isEmpty { Text(extensionReason(reason)).foregroundStyle(.orange) }
            }.padding(10).frame(maxWidth: .infinity, alignment: .leading)
          }
          GroupBox("当前版本") {
            LabeledContent("客户端加载", value: client != nil ? "已加载" : (row.active ? "无活动界面" : "未加载")).padding(10).frame(maxWidth: .infinity, alignment: .leading)
            if slots.contains("dunlin.workbench") || slots.contains("shell.overlay") {
              Text("旧版客户端共用的浏览器数据已保留。由于无法核对写入版本，当前插件使用单独的数据空间。")
                .font(.caption).foregroundStyle(.secondary).padding(.horizontal, 10)
            }
          }
        }.textSelection(.enabled)
      }
      HStack {
        Button("返回插件列表", action: close).keyboardShortcut(.cancelAction)
        Spacer()
        if let client, row.active {
          let workbench = slots.contains("dunlin.workbench")
          Button("查看集成界面") { openSurface(client, chat) }
            .buttonStyle(.borderedProminent)
            .disabled(!workbench && (chat == nil || !slots.contains(where: { ["conversation.composer.dock","conversation.chat.reasoning.body"].contains($0) })))
            .accessibilityIdentifier("plugin.compat.open")
        }
      }
    }.padding(28).frame(width: 690, height: 580)
  }
}
