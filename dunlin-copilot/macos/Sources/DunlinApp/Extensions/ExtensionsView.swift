import AppKit
import SwiftUI
import CDesktop

struct CompatibilityStatus:Decodable {
  let storedProfile: Bool?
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
  struct File: Decodable, Identifiable {
    let package: String
    let file: String?
    let sha256: String
    var id: String { package + "/" + (file ?? "") }
  }
  struct RetainedFile: Decodable { let package: String; let file: String; let sha256: String }
  let retainedFiles: [RetainedFile]?
  let files:[File]
}
struct CompatibilityEnginePlan: Decodable {
  let repair: Bool?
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
      if repair == true { request["repair"] = true }
      else if let assetDigest = target.assetDigest { request["assetDigest"] = assetDigest }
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
    case "published": return appText("extensions.switched_3df4294a9")
    case "cancelled": return appText("agent_collaboration.canceled_a37778f17")
    case "failed": return appText("extensions.candidature_failed_4c1764bb2")
    case "stopped": return appText("extensions.original_engine_stopped_49a41857d")
    case "preparing": return appText("extensions.getting_ready_5f2ed701d")
    case "switching": return appText("extensions.switching_bac1f7a46")
    default: return appText("agent_collaboration.results_verified_79989e841")
    }
  }

  var previousEngineStatus: String? {
    if oldStopped { return appText("extensions.original_engine_confirmed_4ff4e62fd") }
    if state == "failed" || state == "cancelled" { return appText("extensions.going_10cea07ba") }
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
    return appText("extensions.extension_runs_639a9dbde")
  }
  return appText("extensions.extension_run_independently_6ae1390ad")
}
struct ExtensionVersion:Decodable,Identifiable {
  var id:String{version};var label:String{guard let upstream=manifest.upstreamVersion,let revision=manifest.adapterRevision else{return version};return appText("extensions.fit_fb1440830", "\(upstream)", "\(revision)")};let version:String;let digest:String;let manifest:ExtensionManifest;let quarantined:Bool;let reason:String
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
    guard !busy,!terminating else{completion(appText("extensions.plugin_confirmed_c77d4738b"));return}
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
        guard self.identityEpoch == epoch else { completion(appText("extensions.identity_changed_sign_out_again_6ddae2654")); return }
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
    // 健康检查也共用此入口。回调不能反向持有自己的容器，否则每次轮询都会留下取消控制。
    box.approve={ [weak box] _,text in
      guard let box else { return 0 }
      return DispatchQueue.main.sync {
        guard self.identityEpoch==epoch,!box.isCancelled(),let bytes=text.data(using:.utf8),let value=(try? JSONSerialization.jsonObject(with:bytes)) as? [String:Any],let question=value["question"] as? [String:Any],let title=question["question"] as? String,let detail=question["detail"] as? String,let options=question["options"] as? [[String:Any]],options.count==2 else{return 0}
        let alert=NSAlert();alert.messageText=appText("extensions.plugin_operation_needs_confirm_7dd8711ca");alert.informativeText=appText("extensions.valid_operation_only_089164ba2", "\(value["package"] as? String ?? "")")
        let scroll=NSScrollView(frame:NSRect(x:0,y:0,width:620,height:260));scroll.hasVerticalScroller=true;scroll.borderType = .bezelBorder
        let text=NSTextView(frame:scroll.bounds);text.isEditable=false;text.isSelectable=true;text.font = .systemFont(ofSize:13);text.string=title+"\n\n"+detail;text.textContainerInset=NSSize(width:10,height:10);text.isVerticallyResizable=true;text.autoresizingMask = [.width];text.textContainer?.widthTracksTextView=true;scroll.documentView=text;alert.accessoryView=scroll
        alert.addButton(withTitle:options[0]["label"] as? String ?? appText("extensions.only_once_allowed_b2d93b64a"));alert.addButton(withTitle:options[1]["label"] as? String ?? appText("common.cancel"));alert.buttons[0].keyEquivalent="";alert.window.defaultButtonCell=nil
        return alert.runModal() == .alertFirstButtonReturn && !box.isCancelled() ? 1:0
      }
    }
    box.event={ [weak box] topic,text in
      DispatchQueue.main.async{if self.identityEpoch==epoch {event?(text)}}
      if topic == "compat.progress" { box?.waitForDownload() }
    }
    queue.async {
      var hooks=dc_hooks(user:Unmanaged.passUnretained(box).toOpaque(),event:{ctx,topic,text in guard let ctx,let topic,let text else{return};Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().event(String(cString:topic),String(cString:text))},approve:{ctx,name,text in guard let ctx,let name,let text else{return 0};let box=Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue();return box.isCancelled() ? 0:box.approve(String(cString:name),String(cString:text))},cancelled:{ctx in guard let ctx else{return 1};return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1:0})
      let result=self.decode(dc_extensions_call(handle.raw,raw,&hooks),as:WorkspaceReply<T>.self) ?? WorkspaceReply(ok:false,error:appText("extensions.extension_service_did_99f307834"),data:nil)
      // C 只在同步调用期间借用 box。返回后立即断开界面引用，再通知调用方复用或释放控制器。
      box.approve = { _, _ in 0 }
      box.event = { _, _ in }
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
        if !result.ok || (result.data?.failed ?? 0)>0 {self.error=appText("extensions.part_extension_could_f71c3a1e3")}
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
        notice(appText("extensions.environment_directly_usable_0ff3be136"), appText("extensions.versions_service_checks_b4dae3c13"), tint: store.themeTint)
        VStack(spacing: 0) {
          fact(appText("extensions.environmental_location_8eab5bfd6"), detected.node); Divider()
          fact(appText("catalog.compatible_baselines_c5694d560"), detected.baseline); Divider()
          fact(appText("extensions.source_completeness_2ce3eebef"), appText("extensions.authenticated_0a1b6f1b5"))
        }.padding(.horizontal,20).background(store.themeSurface)
        HStack {
          Button(appText("common.back")) { self.detected = nil }
          Button(appText("extensions.select_another_position_c74be8ce3")) { if chooseNode() { self.detected = nil; inspect() } }
          Spacer()
          Button(appText("extensions.reuse_open_95dc9be0b")) { node = detected.node; self.detected = nil; prepare(false) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.reuse")
        }
      } else if showUpgrade {
        Text(appText("extensions.upgrade_compatibility_environm_88ccf3184")).font(.title3.weight(.semibold))
        Text(appText("extensions.preserve_existing_environment_993fc0651")).foregroundStyle(.secondary)
        VStack(spacing: 0) {
          fact(appText("extensions.selected_engine_cc469b7a8"), node.isEmpty ? appText("extensions.local_test_2f4195aed") : node); Divider()
          fact(appText("extensions.target_compatible_baseline_c282caa5e"), status?.baseline ?? appText("extensions.waiting_test_f97f6a88e")); Divider()
          fact(appText("extensions.dsh_plugins_installed_686d0045f"), appText("extensions.text_93c883456", "\(plugins.count)"))
        }.padding(.horizontal,20).background(store.themeSurface)
        ForEach(plugins) { plugin in
          fact(plugin.selected?.manifest.displayName ?? plugin.package,
               plugin.selected?.reason.isEmpty == false ? extensionReason(plugin.selected?.reason ?? "") : appText("extensions.candidate_environment_still_ne_ba74b4779"))
        }
        Text(appText("extensions.installed_application_director_981100504")).foregroundStyle(.secondary)
        HStack {
          Button(appText("common.cancel")) { showUpgrade = false }.accessibilityIdentifier("compat.upgrade.cancel")
          Spacer()
          Button(appText("extensions.upgrade_verify_fb7295c3c")) { showUpgrade = false; prepare(true) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.upgrade.confirm")
        }
      } else if let upgradeFailure {
        notice(appText("extensions.upgrade_completed_74339e385"), extensionReason(upgradeFailure), tint: .orange)
        VStack(spacing: 0) {
          fact(appText("extensions.state_environment_7b5f3ffcc"), status?.healthy == true ? appText("extensions.still_available_6c993c2f9") : label(status?.state ?? "off")); Divider()
          fact(appText("extensions.new_environmental_status_1a93ea050"), appText("extensions.enabled_f95ea7f4c")); Divider()
          fact(appText("extensions.plugin_configuration_f78265089"), appText("extensions.saved_e309f2263"))
        }.padding(.horizontal,20).background(store.themeSurface)
        HStack {
          Button(appText("extensions.return_environment_587cfa8a6")) { self.upgradeFailure = nil }
          Spacer()
          Button(appText("extensions.retry_upgrade_25bc6c7df")) { self.upgradeFailure = nil; showUpgrade = true }.buttonStyle(.borderedProminent)
        }
      } else {
    VStack(alignment:.leading,spacing:36) {
      if !busy && fault == nil && status?.state != "outdated" { HStack(spacing:24) {
        VStack(alignment:.leading,spacing:6) {
          Text(appText("extensions.enable_dsh_compatibility_1deb29116")).font(.body.weight(.medium))
          Text(status?.enabled == true ? appText("extensions.disables_stop_receiving_838b435fc") : appText("extensions.only_dsh_compatible_plugins_re_44ff49efb")).font(.callout).foregroundStyle(.secondary)
        }
        Spacer()
        Toggle(appText("extensions.enable_dsh_compatibility_1deb29116"),isOn:Binding(get:{status?.enabled == true},set:{if $0 {inspect()}else{disable()}}))
          .labelsHidden().toggleStyle(.switch).disabled(busy || status == nil).accessibilityIdentifier("compat.enabled")
      }.padding(.horizontal,20).frame(minHeight:65).background(store.themeSurface) }
      VStack(alignment: .leading, spacing: 10) {
        Text(busy ? (preparingUpgrade ? appText("extensions.upgrading_compatibility_enviro_3c9c4a982") : label(phase)) :
             fault != nil ? appText("extensions.compatible_environment_prepara_ce6af3923") :
             status?.healthy == true ? appText("extensions.compatible_environment_place_161794a11") : appText("extensions.status_09bb6d0d1") + label(status?.state ?? "off"))
          .font(.headline.weight(.semibold))
        Text(fault.map(extensionReason) ?? (busy && preparingUpgrade ? appText("extensions.candidate_environment_being_633f31c15") :
          status?.healthy == true ? appText("extensions.version_approved_59ba65ec5") : appText("extensions.common_chats_project_operation_b41859426")))
          .foregroundStyle(.secondary).textSelection(.enabled)
        if busy {
          HStack {
            ProgressView().controlSize(.small)
            Text(label(phase)).foregroundStyle(.secondary)
            Spacer()
            if phase == "downloading" {
              Button(downloadPaused ? appText("extensions.keep_downloading_7730fe6c7") : appText("chat_schedule.pause_8d12fc0d4")) {
                guard let cancel else { return }
                downloadPaused = store.setCompatibilityDownloadPaused(!downloadPaused, for: cancel)
              }.accessibilityIdentifier("compat.download.pause")
            }
            Button(preparingUpgrade ? appText("extensions.cancel_upgrade_7a77ce187") : appText("common.cancel")) { cancel?.cancel() }.disabled(cancel == nil)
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
            fact(label(step), phase == step ? (step == "downloading" && downloadPaused ? appText("interface.paused") : appText("agent_task_progress.ongoing_dc9591e56")) : finished ? appText("agent_collaboration.completed_f28461bb4") : reused ? appText("extensions.reuse_local_component_9683b6ef9") : appText("agent_activity.wait_251bc40e7"))
            if step != "starting" { Divider() }
          }
        }.padding(.horizontal, 20).background(store.themeSurface)
      } else if fault != nil {
        VStack(spacing: 0) {
          fact(appText("extensions.state_environment_6054b3301"), appText("extensions.available_460b3574e")); Divider()
          fact(appText("extensions.dsh_plugin_installation_a22ebcc91"), appText("interface.paused")); Divider()
          fact(appText("extensions.normal_chats_items_21ec82aa0"), appText("extensions.retainable_33febc7e5"))
        }.padding(.horizontal, 20).background(store.themeSurface)
      } else if status?.healthy == true {
        VStack(spacing:0) {
          fact(appText("extensions.source_a488e93d6"),status?.node ?? "");Divider()
          fact(appText("catalog.compatible_baselines_c5694d560"),status?.baseline ?? "");Divider()
          fact(appText("extensions.version_service_check_7ba267560"),appText("extensions.pass_1e9f2561b"));Divider()
          fact(appText("extensions.plugin_status_9ca9c208a"),appText("extensions.available_restricted_da0f0204c", "\(plugins.filter{$0.selected?.reason.isEmpty == true}.count)", "\(plugins.filter{$0.selected?.reason.isEmpty == false}.count)"))
        }.padding(.horizontal,20).background(store.themeSurface)
      } else if status?.state == "outdated" && !busy {
        VStack(spacing: 0) {
          fact(appText("extensions.test_results_a63cd6a7f"), appText("extensions.selected_engine_does_8c22c29d3")); Divider()
          fact(appText("extensions.existing_environment_d96de230c"), appText("extensions.reservations_670ec25af")); Divider()
          fact(appText("extensions.recommended_modalities_d7e6ba0b2"), appText("extensions.prepare_new_environment_f3eaa15c4"))
        }.padding(.horizontal,20).background(store.themeSurface)
      } else if !busy {
        VStack(alignment:.leading,spacing:24) {
          Text(appText("extensions.what_happens_enabled_a68048f50")).font(.headline.weight(.semibold))
          Text(appText("extensions.checks_whether_there_complete_ff8579003"))
          Text(appText("extensions.reconciliation_node_js_f5a2e59f5"))
          Text(appText("extensions.allows_installation_compatible_1d0b9e9a0"))
        }.font(.body).padding(.horizontal,20)
      }
      if !error.isEmpty && error != fault {Label(extensionReason(error),systemImage:"exclamationmark.triangle").foregroundStyle(.orange).textSelection(.enabled)}
      DisclosureGroup(appText("extensions.select_engine_diagnosis_inform_3f7580e02")) {
        VStack(alignment:.leading,spacing:12) {
          HStack {TextField(appText("extensions.node_js_path_auto_detected_1c90cb7a9"),text:$node).textFieldStyle(.roundedBorder).accessibilityIdentifier("compat.node");Button(appText("extensions.select_4aea6b5ff")){chooseNode()}}.disabled(busy)
          Text(appText("extensions.select_node_js_74dba3a44")).font(.caption).foregroundStyle(.secondary)
          if let fault { Text(fault).font(.caption.monospaced()).textSelection(.enabled) }
          if let status,status.generation>0 {LabeledContent(appText("extensions.environmental_generation_05a0ffb60"),value:String(status.generation)).font(.caption)}
        }.padding(.top,12)
      }
      if !busy { HStack {
        if status?.healthy == true {
          Button(appText("catalog.verify_switch_da8f208a7")) {
            if !node.isEmpty && node != status?.node { reviewEngine() }
            else if chooseNode() { reviewEngine() }
          }
        }
        Button(appText("extensions.toggle_record_2964710a5")) { loadEngineHistory() }.accessibilityIdentifier("compat.transition.history")
        if fault != nil { Button(appText("extensions.cancel_enabled_d11938f9b")) { disable() } }
        Spacer()
        if status?.healthy == true {Button(appText("extensions.browse_dsh_plugins_815ac9312")){shop=true}.buttonStyle(.borderedProminent)}
        else {Button(fault != nil ? appText("extensions.ready_try_again_39365fca8") : status?.state == "outdated" ? appText("extensions.view_promotion_risk_5316555ca") : status?.enabled == true ? appText("extensions.detect_restore_d30d0d652"):appText("extensions.open_prepare_compatibility_f633a5d46")){if status?.state == "outdated" {showUpgrade=true}else{inspect()}}.buttonStyle(.borderedProminent).disabled(busy).accessibilityIdentifier("compat.prepare")}
      } }
      Text(appText("extensions.each_plugin_still_independentl_0566317f2")).font(.caption).foregroundStyle(.secondary)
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
        VStack {HStack {Text(appText("catalog.plugin_store_d4296f50f")).font(.title2);Spacer();Button(appText("common.done")){shop=false}};ScrollView {CatalogView(initialKind:"plugin",closeMarketplace:{shop=false})}}.padding(26).frame(width:950,height:680)
      }
  }
  private func engineReviewView(_ plan: CompatibilityEnginePlan) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      if plan.repair == true {
        Text(appText("extensions.rehabilitate_dsh_environment_2e524ea9a")).font(.title3.weight(.semibold))
        Text(appText("extensions.last_used_node_compatible_be5a999bb"))
          .fixedSize(horizontal: false, vertical: true)
        if let retained = plan.workerProfile?.retainedFiles, !retained.isEmpty {
          Text(appText("extensions.following_plugin_file_6a1052da8"))
            .font(.callout.weight(.medium))
          ForEach(retained, id: \.file) { file in
            Text("\(file.package) · \(file.file) · \(file.sha256.prefix(12))")
              .font(.caption.monospaced()).help(file.sha256).textSelection(.enabled)
          }
        }
        HStack {
          Button(appText("common.cancel")) { engineReview = nil }.accessibilityIdentifier("compat.repair.cancel")
          Spacer()
          Button(appText("extensions.confirm_repair_start_1433ca14c")) { switchEngine(plan) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.repair.confirm")
        }
      } else {
        Text(plan.rollback == nil ? appText("extensions.audit_compatible_engine_switch_5510758ec") : appText("extensions.audit_restore_previous_901959336")).font(.title3.weight(.semibold))
      }
      fact(appText("extensions.engine_46cbcb7c5"), plan.current.path)
      Text(plan.current.sha256).font(.caption.monospaced()).textSelection(.enabled)
      fact(appText("extensions.compatible_baseline_1521f62a1"), plan.current.baseline)
      fact(appText("extensions.target_engine_7540c056f"), plan.target.path)
      Text(plan.target.sha256).font(.caption.monospaced()).textSelection(.enabled)
      fact(appText("extensions.target_compatible_baseline_c282caa5e"), plan.target.baseline)
      if plan.current.assets != plan.target.assets {
        fact(appText("extensions.assets_ac19dc9ae"), plan.current.assets)
        fact(appText("extensions.target_assets_94e8ea9b5"), plan.target.assets)
      }
      Text(appText("extensions.list_assets_e2f09ac73") + plan.current.assetSha256).font(.caption.monospaced()).textSelection(.enabled)
      Text(appText("extensions.list_targeted_assets_bfafeb1c6") + plan.target.assetSha256).font(.caption.monospaced()).textSelection(.enabled)
      if let workerProfile = plan.workerProfile {
        fact(appText("extensions.copy_separate_environment_info_52b0f6cfa"), appText("extensions.items_8af892e81", "\(workerProfile.files.count)"))
        if plan.repair == true {
          ForEach(workerProfile.files) { item in
            Text([item.package, item.file, String(item.sha256.prefix(12))].compactMap { $0 }.joined(separator: " · "))
              .font(.caption.monospaced()).help(item.sha256).textSelection(.enabled)
          }
        }
      }
      if let restore = plan.restoreClientStorage, !restore.isEmpty {
        Text(appText("extensions.client_information_these_1b760f50f")).foregroundStyle(.secondary)
        ForEach(restore) { data in fact(data.package, data.sha256 == nil ? appText("extensions.restore_as_unwritten_158032de7") : data.source) }
      } else if let storage = plan.clientStorage, !storage.isEmpty {
        fact(appText("extensions.keep_client_information_return_e0bdef028"), appText("extensions.plugins_991d18182", "\(storage.count)"))
      }
      if plan.affected.isEmpty { Text(appText("extensions.there_currently_dsh_a1f3cbd21")).foregroundStyle(.secondary) }
      else {
        Text(appText("extensions.following_plugins_ae866375a"))
          .foregroundStyle(.secondary)
        ForEach(plan.affected) { plugin in fact(plugin.package, plugin.version) }
      }
      if plan.repair != true {
        HStack {
          Button(appText("common.cancel")) { engineReview = nil }
          Spacer()
          Button(plan.rollback == nil ? appText("extensions.confirm_switch_4ed43b57b") : appText("extensions.confirm_recovery_51e44d56e")) { switchEngine(plan) }
            .buttonStyle(.borderedProminent).accessibilityIdentifier("compat.transition.confirm")
        }
      }
    }
  }

  private func engineHistoryView(_ receipts: [CompatibilityEngineReceipt]) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(appText("extensions.compatible_engine_switching_re_9ae82d2d9")).font(.title2)
      if receipts.isEmpty { Text(appText("extensions.there_record_a62927c9a")).foregroundStyle(.secondary) }
      ScrollView {
        VStack(alignment: .leading) {
          ForEach(receipts) { receipt in
            VStack(alignment: .leading, spacing: 6) {
              Text(receipt.label).font(.headline)
              Text(receipt.plan.current.path + " → " + receipt.plan.target.path)
                .font(.caption).textSelection(.enabled)
              Text(appText("extensions.original_list_assets_ff97e3ae3") + receipt.plan.current.assetSha256)
                .font(.caption.monospaced()).textSelection(.enabled)
              Text(appText("extensions.list_targeted_assets_bfafeb1c6") + receipt.plan.target.assetSha256)
                .font(.caption.monospaced()).textSelection(.enabled)
              if let previousEngineStatus = receipt.previousEngineStatus {
                Text(previousEngineStatus).foregroundStyle(.secondary)
              }
              if !receipt.error.isEmpty { Text(extensionReason(receipt.error)).foregroundStyle(.secondary) }
              if receipt.rollbackAvailable {
                Button(appText("extensions.restoring_previous_engine_c910012fe")) {
                  engineHistory = nil
                  reviewEngine(rollback: receipt.id)
                }
              } else if receipt.state == "published" {
                Text(appText("extensions.record_cannot_used_recovery_right_abca0a36a")).foregroundStyle(.secondary)
              }
              Divider()
            }.frame(maxWidth: .infinity, alignment: .leading)
          }
        }
      }
      HStack { Spacer(); Button(appText("common.done")) { engineHistory = nil } }
    }.padding(24).frame(width: 680, height: 460)
  }

  private func loadEngineHistory() {
    store.extensionRequest(["op": "compat.transitions"], as: [CompatibilityEngineReceipt].self) { result in
      if let receipts = result.data, result.ok {
        engineHistory = EngineHistory(receipts: receipts)
      } else { error = result.error ?? "compatibility_transition_history_unavailable" }
    }
  }

  private func reviewEngine(rollback: Int64? = nil, assetDigest:String? = nil, repair: CompatibilityDetection? = nil) {
    guard !busy else { return }
    var request: [String: Any] = ["op": "compat.plan"]
    if let repair {
      request["repair"] = true
      request["node"] = repair.node
    } else if let rollback { request["rollback"] = rollback }
    else if let assetDigest { request["assetDigest"] = assetDigest }
    else { request["node"] = node }
    busy = true
    error = ""
    store.extensionRequest(request, as: CompatibilityEnginePlan.self) { reply in
      busy = false
      if reply.ok, let plan = reply.data { engineReview = plan }
      else if let repair, reply.error == "compatibility_engine_already_selected" {
        // 同一个摘要只需按原流程恢复，不能借修复重建授权。
        detected = repair
      }
      else { error = reply.error ?? "compatibility_candidate_identity_unavailable" }
    }
  }

  private func switchEngine(_ plan: CompatibilityEnginePlan) {
    engineReview = nil
    busy = true
    downloadPaused = false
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
    // Homebrew 换版后原有 Cellar 路径可能消失。仅对已保存且缺失的路径重新发现，
    // 用户明确输入的其他错误路径仍原样报错。
    let restoring = status?.healthy == false &&
      ((status?.enabled == true && status?.state == "stopped") || status?.storedProfile == true)
    let probe = restoring && node == status?.node && !FileManager.default.fileExists(atPath: node) ? "" : node
    store.extensionRequest(["op":"compat.detect", "node":probe], as:CompatibilityDetection.self, cancel:box) { reply in
      busy = false; cancel = nil
      if reply.ok, let candidate = reply.data {
        switch candidate.action {
        case "reuse":
          if restoring { reviewEngine(repair: candidate) }
          else { detected = candidate }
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
      else {error=r.error ?? appText("extensions.preparation_completed_2cd157d9b");if error == "cancelled" {error=""};if confirmed && !error.isEmpty {upgradeFailure=error};reload()}
    }
  }
  private func disable(){busy=true;store.extensionRequest(["op":"compat.disable"],as:CompatibilityStatus.self){r in busy=false;status=r.data;error=r.error ?? "";store.refreshThemes();reload()}}
  @discardableResult private func chooseNode()->Bool {let panel=NSOpenPanel();panel.canChooseDirectories=false;panel.canChooseFiles=true;panel.allowsMultipleSelection=false;if panel.runModal() == .OK,let url=panel.url{node=url.path;return true};return false}
  private func label(_ state:String)->String {switch state{case "outdated":return appText("extensions.engine_version_does_match_9d25a6a2d");case "off":return appText("extensions.unopened_3cffa9757");case "stopped":return appText("chat_goal.waiting_recovery_20f8e5ca6");case "probing":return appText("extensions.testing_environment_89b725647");case "downloading":return appText("extensions.download_supported_engines_5936c0b49");case "verifying":return appText("extensions.verify_downloads_c2163b1a1");case "starting":return appText("extensions.validate_compatibility_service_24f7d9c2a");case "ready":return appText("extensions.ready_ab27f80d0");case "faulted":return appText("extensions.preparation_completed_2cd157d9b");default:return state}}
}
private struct ExtensionBindingRequest {let row:ExtensionRow;let version:String}
struct ExtensionsView:View {
  var onLogs: () -> Void = {}
  @EnvironmentObject var store:WorkspaceStore
  // 清单异步返回。只有当前身份成功读到空数组，才可以告诉用户本地库为空。
  private enum Inventory {
    case loading
    case loaded([ExtensionRow])
    case failed(String)
  }
  @State private var inventory: Inventory = .loading
  @State private var inventoryRequest = 0
  private var rows: [ExtensionRow] {
    if case let .loaded(items) = inventory { return items }
    return []
  }
  @State private var filter = ""
  @State private var onlyActive = false
  @State private var environment: CompatibilityStatus?
  private var visibleRows: [ExtensionRow] {
    let search = filter.trimmingCharacters(in: .whitespacesAndNewlines)
    return rows.filter { row in
      (!onlyActive || row.active) && (search.isEmpty ||
        [row.package, row.selected?.manifest.displayName ?? "", row.selected?.manifest.engines.host ?? "", row.source]
          .contains { $0.localizedCaseInsensitiveContains(search) })
    }.sorted { $0.package.localizedStandardCompare($1.package) == .orderedAscending }
  }

  private var runtimeBar: some View {
    let ready = environment?.healthy == true
    return HStack(spacing: 12) {
      Image(systemName: ready ? "checkmark.circle.fill" : "puzzlepiece.extension")
        .foregroundStyle(ready ? Color.green : Color.secondary).font(.title3)
      VStack(alignment: .leading, spacing: 3) {
        Text(ready ? appText("catalog.dsh_compatible_environment_rea_f41cb98be") : environment == nil ? appText("catalog.checking_compatibility_environ_093056332") :
          environment?.enabled == true ? appText("extensions.dsh_compatible_environment_awa_97d73468a") : appText("extensions.dsh_compatible_environment_ope_511bd7e7a"))
          .font(.body.weight(.medium))
        Text(ready ? environment?.baseline ?? "" : appText("extensions.impacts_dsh_plugins_only_pytho_26985574b"))
          .font(.caption).foregroundStyle(.secondary)
      }
      Spacer()
      Button(ready ? appText("extensions.environment_settings_f812dc4f8") : environment?.enabled == true ? appText("extensions.check_fix_594c3e01f") : appText("extensions.open_compatibility_5d14412ee")) {
        store.settingsSection = "DSH 兼容环境"
      }.disabled(busy || environment == nil).accessibilityIdentifier("plugin.environment")
    }
    .padding(14).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
  }

  @ViewBuilder private func rowHeader(_ row: ExtensionRow, theme: Bool) -> some View {
    let host = row.selected?.manifest.engines.host ?? ""
    let name = row.selected?.manifest.displayName ?? row.package
    let version = row.selected?.label ?? row.version
    let kind = theme ? appText("extensions.original_theme_99b922acb") : host == "node-dsh" ? "DSH" : host.hasPrefix("python") ? "Python" : host
    HStack(spacing: 10) {
      Image(systemName: theme ? "paintpalette" : host == "node-dsh" ? "puzzlepiece.extension" : "terminal")
        .font(.system(size: 16)).foregroundStyle(store.themeTint)
        .frame(width: 34, height: 34).background(store.themeTint.opacity(0.09), in: RoundedRectangle(cornerRadius: 8))
      VStack(alignment: .leading, spacing: 3) {
        Text(verbatim: name).font(.body.weight(.semibold)).lineLimit(1).truncationMode(.middle)
          .help(row.package)
        HStack(spacing: 6) {
          Text(kind)
          Text("·")
          Button(appText("extensions.version_d7fd00eb7") + version) { versionRow = row }
            .buttonStyle(.link).disabled(busy).accessibilityIdentifier("plugin.versions." + row.package)
        }.lineLimit(1).font(.caption).foregroundStyle(.secondary)
      }.frame(maxWidth: .infinity, alignment: .leading)
      if theme {
        Button(appText("extensions.appearance_settings_e24bc62be")) { store.settingsSection = "外观" }
          .accessibilityIdentifier("plugin.appearance." + row.package)
      } else {
        Text(row.active ? appText("interface.active") : row.enabled ? appText("extensions.waiting_restart_42dbfe8c1") : appText("extensions.disabled_a8c3698b5"))
          .font(.caption).foregroundStyle(.secondary).fixedSize()
        Toggle(appText("extensions.enable_f4f0ead11"), isOn: Binding(get: { row.active }, set: { bind(row, version: row.version, enable: $0) }))
          .toggleStyle(.switch).labelsHidden().controlSize(.small)
          .accessibilityIdentifier("plugin.enabled." + row.package)
          .disabled(busy || (!row.active && !(row.selected?.reason.isEmpty ?? false)))
      }
      Divider().frame(height: 20)
      Group {
        Button { detailRow = row } label: { Label(appText("extensions.compatible_details_fdbb25869"), systemImage: "info.circle") }
          .help(appText("extensions.compatible_details_sources_318deca7b")).accessibilityIdentifier("plugin.compat." + row.package)
        if !theme {
          Button { configurationRow = row } label: { Label(appText("extensions.configure_41eacd289"), systemImage: "slider.horizontal.3") }
            .disabled(busy || row.active).help(row.active ? appText("extensions.editable_configuration_after_d_03c4a61b1") : appText("extensions.edit_plugin_configuration_127d98043"))
            .accessibilityIdentifier("plugin.configure." + row.package)
        }
        Button { shop = Marketplace(id: row.package) } label: { Label(appText("extensions.update_e53d1550e"), systemImage: "arrow.triangle.2.circlepath") }
          .help(appText("extensions.view_updates_mall_a5e1147fd")).accessibilityIdentifier("plugin.update." + row.package)
        Button(role: .destructive) { uninstall(row) } label: { Label(appText("extensions.unmount_c8ccd78b5"), systemImage: "trash") }
          .help(appText("extensions.unmount_plugin_e2ca15718")).disabled(busy).accessibilityIdentifier("plugin.uninstall." + row.package)
      }.labelStyle(.iconOnly).buttonStyle(.borderless).imageScale(.medium).foregroundStyle(.secondary)
    }
  }

  // 将查询和展示请求一起传给 sheet，首次打开也能拿到用户实际点选的包。
  private struct Marketplace: Identifiable { let id: String }
  @State private var error = ""
  @State private var shop: Marketplace?
  @State private var contributions:[NativeContribution]=[]
  @State private var versionRow:ExtensionRow?
  @State private var switchRow:ExtensionRow?
  @State private var configurationRow:ExtensionRow?
  @State private var detailRow: ExtensionRow?
  private struct VersionFault: Identifiable {
    let row: ExtensionRow
    let candidate: ExtensionVersion
    var id: String { row.id + ":" + candidate.version }
  }
  @State private var faultRow: VersionFault?
  @State private var faultPolicyVisible = false
  @Environment(\.openWindow) private var openWindow
  @State private var requestedBinding:ExtensionBindingRequest?
  @State private var command:ExtensionCommandSelection?
  @State private var python:PythonStatus?;@State private var pythonPath="";@State private var busy=false
  var body:some View {
    VStack(alignment: .leading, spacing: 16) {
      runtimeBar
      HStack(spacing: 12) {
        Text(appText("extensions.downloaded_plugin_381920496")).font(.headline)
        if case .loaded(let items) = inventory {
          Text(appText("extensions.enabled_088e12093", "\(items.count)", "\(items.filter(\.active).count)"))
            .font(.caption).foregroundStyle(.secondary)
        }
        Spacer()
        Button(appText("extensions.open_plugin_store_d78d5bb81")) { shop = Marketplace(id: "") }.buttonStyle(.borderedProminent)
          .accessibilityIdentifier("plugin.market")
        Menu(appText("extensions.add_plugin_038a2d003")) {
          Button(appText("extensions.open_plugin_store_d78d5bb81")) { shop = Marketplace(id: "") }
          Button(appText("extensions.import_local_directory_be5969a2b"), action: importLocal)
        }.fixedSize()
      }
      if case .loading = inventory {
        HStack(spacing: 8) {
          ProgressView().controlSize(.small)
          Text(appText("common.loading")).foregroundStyle(.secondary)
            .accessibilityIdentifier("plugin.inventory.loading")
        }.frame(maxWidth: .infinity, minHeight: 90)
      } else if case .failed(let reason) = inventory {
        VStack(spacing: 10) {
          Text(extensionReason(reason)).foregroundStyle(.secondary).textSelection(.enabled)
          Button(appText("common.retry"), action: loadInventory)
            .accessibilityIdentifier("plugin.inventory.retry")
        }.frame(maxWidth: .infinity, minHeight: 90)
      } else if rows.isEmpty {
        ContentUnavailableView(appText("extensions.there_plugins_3b6a64e7f"), systemImage: "puzzlepiece.extension",
          description: Text(appText("extensions.downloads_adds_local_directory_6f05ae805")))
      } else {
        HStack(spacing: 12) {
          TextField(appText("extensions.search_plugin_name_type_5e520daf7"), text: $filter).textFieldStyle(.roundedBorder)
            .accessibilityIdentifier("plugin.filter")
          Toggle(appText("extensions.only_enabled_22a8864e1"), isOn: $onlyActive).accessibilityIdentifier("plugin.activeOnly")
        }
        VStack(spacing: 0) {
          let visible = visibleRows
          if visible.isEmpty {
            Text(appText("extensions.eligible_plugins_0b9d2af3e")).foregroundStyle(.secondary).padding(18)
          }
          ForEach(visible) { row in
            if row.id != visible.first?.id { Divider().padding(.horizontal, 14) }
            VStack(alignment: .leading, spacing: 8) {
              rowHeader(row, theme: row.selected?.manifest.engines.host == "native-theme")
              if row.enabled && !row.active && row.selected?.reason.isEmpty == true {
                Button(appText("extensions.restart_dced8ae46")) { bind(row, version: row.version, enable: true) }.disabled(busy)
              }
              if let selected = row.selected, selected.quarantined {
                Button(appText("extensions.malfunction_details_f34537e6e")) { faultRow = VersionFault(row: row, candidate: selected) }.accessibilityIdentifier("plugin.fault." + row.package)
              }
              if let reason = row.selected?.reason, !reason.isEmpty,
                 reason != "dsh_environment_not_ready" || environment?.healthy == true {
                Label(extensionReason(reason), systemImage: "exclamationmark.circle")
                  .font(.caption).foregroundStyle(.orange)
              }
            if row.active && (row.selected?.manifest.client?.slots.contains("dunlin.workbench") ?? false) {Button(appText("extensions.open_desk_6230974fb")){store.pluginPageID="react:"+row.runtimeID;store.route="plugin"}}
            if row.active && row.package=="dsh-catppuccin" {Button(appText("extensions.theme_settings_bff9697bb")){store.settingsSection="外观"}}
            let tools=contributions.filter{$0.plugin==row.runtimeID && $0.kind=="command" && !($0.command?.hasPrefix("route:") ?? false) && !($0.command?.hasPrefix("ws:") ?? false)}
            if !tools.isEmpty {DisclosureGroup(appText("extensions.plugin_tool_7d8e11e6f", "\(tools.count)")) {
              VStack(alignment:.leading,spacing:8){
                Text(appText("extensions.model_calls_tool_86d159abe")).font(.caption).foregroundStyle(.secondary)
                ForEach(tools){item in Button(item.title ?? item.command ?? appText("extensions.plugin_tool_9efdc7f03")){command=ExtensionCommandSelection(source:row.source,package:row.package,command:item.command ?? "",title:item.title ?? row.package,version:row.version,instance:store.pluginClients.first(where:{$0.runtimeID==row.runtimeID})?.instance)}.disabled(!row.active)}
              }.padding(.vertical,8)
            }.accessibilityIdentifier("plugin.tools." + row.package)}
            let diagnostics=contributions.filter{$0.plugin==row.runtimeID && ($0.command?.hasPrefix("route:")==true || $0.command?.hasPrefix("ws:")==true)}
            if !diagnostics.isEmpty {DisclosureGroup(appText("extensions.advanced_compatible_diagnosis_62904a5e5")) {
              VStack(alignment:.leading,spacing:8){
                Text(appText("extensions.development_trouble_positionin_b76eef799")).font(.caption).foregroundStyle(.secondary)
                ForEach(diagnostics){item in Button(item.title ?? item.command ?? appText("extensions.compatible_interfaces_0b1863617")){command=ExtensionCommandSelection(source:row.source,package:row.package,command:item.command ?? "",title:item.title ?? row.package,version:row.version,instance:store.pluginClients.first(where:{$0.runtimeID==row.runtimeID})?.instance)}}
              }.padding(.vertical,8)
            }}
            }.padding(.horizontal, 14).padding(.vertical, 12)
          }
        }.background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      }
      HStack {
        Text(appText("extensions.operation_diagnosis_01db9b474")).font(.headline)
        Spacer()
        Button(appText("extensions.error_log_7918957c1"), action: onLogs).help(appText("extensions.view_plugin_error_log_c3e1095d4"))
        Button(appText("extensions.fault_strategy_969e2610f")) { faultPolicyVisible = true }
          .accessibilityIdentifier("plugin.fault-policy.open")
      }
      GroupBox(appText("extensions.trusted_host_python_environmen_51a95c7fa")) {
        VStack(alignment:.leading,spacing:14){HStack {Text(python?.healthy == true ? appText("extensions.ready_ab27f80d0"):appText("extensions.unopened_3cffa9757"));Spacer();if python?.healthy == true {Button(appText("extensions.disable_4e6fd0e28")){store.extensionRequest(["op":"python.disable"],as:NoData.self){r in error=r.error ?? "";reload()}}}}
          HStack {TextField(appText("extensions.python_interpreter_absolute_pa_e4bd1b3d9"),text:$pythonPath).textFieldStyle(.roundedBorder);Button(appText("extensions.select_4aea6b5ff")){let p=NSOpenPanel();p.canChooseDirectories=false;if p.runModal() == .OK,let u=p.url{pythonPath=u.path}};Button(appText("extensions.verify_open_0db0d6495")){configurePython()}.disabled(pythonPath.isEmpty||busy)}
          Text(appText("extensions.trusted_plugins_run_1c9269887")).font(.caption).foregroundStyle(.secondary)
        }.padding(12)
      }
      if busy {ProgressView()}
      if !error.isEmpty{Text(extensionReason(error)).foregroundStyle(.red).textSelection(.enabled)}
    }.onAppear(perform:reload).onChange(of:store.pluginFaultNotice){_,_ in reload()}.onChange(of:store.identityEpoch){_,_ in inventory = .loading;filter="";onlyActive=false;environment=nil;contributions=[];command=nil;requestedBinding=nil;configurationRow=nil;detailRow=nil;faultRow=nil;faultPolicyVisible=false;versionRow=nil;switchRow=nil;python=nil;pythonPath="";error="";reload()}
      .sheet(item: $shop, onDismiss: reload) { request in
        VStack {
          HStack {
            Text(appText("catalog.plugin_store_d4296f50f")).font(.title2)
            Spacer()
            Button(appText("common.done")) { shop = nil }
          }
          ScrollView {
            CatalogView(initialKind: "plugin", initialQuery: request.id, closeMarketplace: { shop = nil })
          }
        }.padding(26).frame(width: 950, height: 680)
      }
      .sheet(isPresented:$faultPolicyVisible) {
        PluginFaultPolicySheet().id(store.identityEpoch).settingsSheetSurface(store)
      }
      .sheet(item:$command,onDismiss:reload){selection in ExtensionCommandSheet(selection:selection)}
      .sheet(item:$faultRow,onDismiss:reload) { item in
        PluginFaultDetail(row:item.row, candidate:item.candidate, close:{faultRow=nil})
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
        } else { ContentUnavailableView(appText("extensions.plugin_removed_7275cdf57"), systemImage: "puzzlepiece.extension") }
      }
      .sheet(item:$versionRow) { row in
        VStack(alignment: .leading, spacing: 18) {
          Text((row.selected?.manifest.displayName ?? row.package) + appText("extensions.version_33ba2aacc")).font(.title2.weight(.semibold))
          Text(appText("plugin.scope", store.currentIdentity?.interfaceName ?? "")).foregroundStyle(.secondary)
          ScrollView {
            VStack(spacing: 0) {
              ForEach(row.versions) { candidate in
                HStack {
                  VStack(alignment: .leading, spacing: 4) {
                    Text(candidate.label).font(.headline)
                    Text(candidate.reason.isEmpty ? appText("extensions.downloaded_e2f12da7f") : extensionReason(candidate.reason)).foregroundStyle(.secondary)
                  }
                  Spacer()
                  if row.version == candidate.version { Text(appText("extensions.version_837bc9576")).foregroundStyle(.secondary) }
                  if candidate.quarantined {
                    Button(appText("extensions.check_malfunctions_25a73fd12")) {
                      versionRow = nil
                      DispatchQueue.main.async { faultRow = VersionFault(row: row, candidate: candidate) }
                    }.accessibilityIdentifier("plugin.fault.version." + candidate.version)
                  } else if row.version != candidate.version {
                    Button(appText("extensions.use_version_df507c1dd")) {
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
            Button(appText("extensions.view_available_updates_f0bc8b7e1")) {
              versionRow = nil
              DispatchQueue.main.async { shop = Marketplace(id: row.package) }
            }
            Button(appText("extensions.toggle_record_1cba9bae1")) {versionRow=nil;DispatchQueue.main.async {switchRow=row}}
            Spacer()
            Button(appText("common.done")) {versionRow=nil}
          }
        }.padding(28).frame(width:620,height:420)
      }
      .sheet(item:$switchRow,onDismiss:reload){row in
        ExtensionSwitchHistory(row:row,close:{switchRow=nil})
      }
      .sheet(item:$configurationRow,onDismiss:reload){row in PluginConfigurationSheet(row:row)}
      .alert(appText("extensions.enable_plugins_f66d8f2d2"),isPresented:Binding(get:{requestedBinding != nil},set:{if !$0 {requestedBinding=nil}}),presenting:requestedBinding){request in
        Button(appText("extensions.trust_enable_ae3e9f542")){bind(request.row,version:request.version,enable:true,confirmed:true)}
        Button(appText("common.cancel"),role:.cancel){requestedBinding=nil}
      } message:{request in
        let manifest = request.row.versions.first { $0.version == request.version }?.manifest
        Text("\(request.row.package) · \(request.version)\n\(extensionEnablePermissionDescription(manifest))")
      }
  }
  private func loadInventory() {
    inventoryRequest &+= 1
    let request = inventoryRequest
    guard store.handle != nil else {
      inventory = .failed(appText("extensions.extension_service_did_99f307834"))
      return
    }
    if rows.isEmpty { inventory = .loading }
    store.extensionRequest(["op": "extensions.list"], as: [ExtensionRow].self) { reply in
      // 身份由请求入口校验。页面重复刷新时，只接收同一身份的最近一次清单。
      guard request == inventoryRequest else { return }
      if reply.ok, let items = reply.data {
        inventory = .loaded(items)
      } else {
        inventory = .failed(reply.error ?? appText("extensions.extension_service_did_99f307834"))
      }
    }
  }
  private func updatedInventory(_ items: [ExtensionRow]?) {
    guard let items else { loadInventory(); return }
    inventoryRequest &+= 1
    inventory = .loaded(items)
  }
  private func reload(){
    loadInventory()
    store.extensionRequest(["op":"compat.status"],as:CompatibilityStatus.self) { r in
      environment = r.data
      if let issue = r.error { error = issue }
    }
    reloadContributions()
    store.extensionRequest(["op":"python.status"],as:PythonStatus.self){r in python=r.data;if let p=r.data,!p.executable.isEmpty{pythonPath=p.executable}}
  }
  private func reloadContributions(){store.refreshPluginPages();store.extensionRequest(["op":"extensions.contributions"],as:[NativeContribution].self){r in contributions=r.data ?? []}}
  private func importLocal(){let p=NSOpenPanel();p.canChooseDirectories=true;p.canChooseFiles=false;p.allowsMultipleSelection=false;guard p.runModal() == .OK,let url=p.url else{return};store.extensionRequest(["op":"extensions.import","path":url.path],as:[ExtensionRow].self){r in if r.ok {updatedInventory(r.data);error=""}else{error=r.error ?? appText("extensions.import_failed_01aaebc96")}}}
  private func configurePython(){busy=true;store.extensionRequest(["op":"python.configure","executable":pythonPath],as:NoData.self){r in busy=false;error=r.error ?? "";reload()}}
  private func uninstall(_ row:ExtensionRow){
    let alert=NSAlert();alert.messageText=appText("extensions.unmount_9556eb5d7", "\(row.selected?.manifest.displayName ?? row.package)");alert.informativeText=appText("extensions.disables_plugin_removes_6f39f85cb");alert.addButton(withTitle:appText("extensions.unmount_06bc14b60"));alert.addButton(withTitle:appText("common.cancel"));alert.buttons[0].keyEquivalent="";guard alert.runModal() == .alertFirstButtonReturn else{return}
    busy=true;store.extensionRequest(["op":"extensions.uninstall","source":row.source,"package":row.package],as:[ExtensionRow].self){r in busy=false;error=r.error ?? "";reload();store.refreshThemes();store.refreshPluginPages()}
  }
  private func bind(_ row:ExtensionRow,version:String,enable:Bool,confirmed:Bool=false){
    if enable,!confirmed,let selected=row.versions.first(where:{$0.version==version}),selected.manifest.engines.host != "native-theme" {
      requestedBinding=ExtensionBindingRequest(row:row,version:version);return
    }
    busy=true;store.extensionRequest(["op":"extensions.bind","source":row.source,"package":row.package,"version":version,"enabled":enable,"acceptHostPermissions":enable],as:[ExtensionRow].self){r in busy=false;if r.ok {updatedInventory(r.data);error=""}else{error=r.error ?? appText("extensions.operation_failed_0c3b4cf7a");reload()};reloadContributions();store.refreshThemes()}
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
      Text(appText("extensions.plugin_fault_policy_042a5bfbe")).font(.title2.weight(.semibold))
      Text(appText("extensions.policy_applies_2b9e2d59b"))
        .foregroundStyle(.secondary)
      GroupBox {
        VStack(alignment: .leading, spacing: 12) {
          Toggle(appText("extensions.network_connection_failed_time_b3122bb04"), isOn: $isolateNetworkFailure)
            .accessibilityIdentifier("plugin.fault-policy.network")
          Toggle(appText("extensions.isolation_plugins_services_b50569ed6"), isOn: $isolateRateLimit)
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
        Text(appText("extensions.saved_downtime_policy_9335b42a8")).foregroundStyle(.secondary)
          .accessibilityIdentifier("plugin.fault-policy.status")
      }
      HStack {
        Button(appText("extensions.reread_df7392cc9"), action: load)
          .disabled(busy)
          .accessibilityIdentifier("plugin.fault-policy.reload")
        if busy { ProgressView().controlSize(.small) }
        Spacer()
        SheetDismissButton(appText("common.done"), dismiss: dismiss)
          .disabled(busy)
          .accessibilityIdentifier("plugin.fault-policy.close")
        Button(appText("common.save"), action: save)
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
      Text((row.selected?.manifest.displayName ?? row.package) + appText("extensions.version_switching_719c4192e")).font(.title2)
      if records.isEmpty && !busy && error.isEmpty {Text(appText("extensions.there_record_303cb59b2")).foregroundStyle(.secondary)}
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
              Text(appText("extensions.stop_old_version_start_new_9b92ce795", "\(status(record.previousDispose))", "\(status(record.targetActivate))"))
              Text("\(record.previousDigest.prefix(12)) → \(record.targetDigest.prefix(12))")
                .font(.system(.caption,design:.monospaced))
                .help(appText("extensions.old_version_summary_new_versio_6f04096b3", "\(record.previousDigest)", "\(record.targetDigest)"))
              if !record.error.isEmpty {Text(extensionReason(record.error)).foregroundStyle(.secondary)}
              if record.rollback != "none" {
                Text(appText("extensions.restore_previous_version_6a973e170", "\(status(record.rollback))")).foregroundStyle(.secondary)
              }
              if record.rollbackAvailable {
                Button(appText("extensions.recover_7c122c0e8", "\(record.previousVersion)")){confirmation=record}.disabled(busy)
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
      HStack {Spacer();Button(appText("common.done"),action:close).disabled(busy)}
    }.padding(24).frame(width:610,height:440)
      .onAppear(perform:load)
      .alert(appText("extensions.resume_previous_version_59d7d0577"),isPresented:Binding(get:{confirmation != nil},set:{if !$0{confirmation=nil}}),presenting:confirmation){record in
        Button(appText("extensions.confirm_recovery_51e44d56e")){rollback(record)}
        Button(appText("common.cancel"),role:.cancel){confirmation=nil}
      } message:{record in
        Text(appText("extensions.activated_configured_a25fa6600", "\(record.previousVersion)"))
      }
  }

  private func status(_ code:String)->String {
    switch code {
    case "reported":return appText("extensions.confirmed_d56a511f4")
    case "committed":return appText("extensions.switched_3df4294a9")
    case "reported_failure","failed":return appText("common.failed")
    case "not_started":return appText("extensions.started_f6e0d6919")
    case "unknown":return appText("agent_collaboration.results_verified_79989e841")
    case "running":return appText("grant.waiting_settlement_48e294edd")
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
  case "extension_switch_audit_unavailable":return appText("extensions.switch_record_could_7743c59e0")
  case "extension_switch_finalization_failed","lifecycle_finalization_failed":return appText("extensions.toggle_settlement_failure_chec_1b9691ace")
  case "extension_rollback_unavailable":return appText("extensions.previous_version_configuration_afe33bb95")
  case "extension_client_data_incompatible":return appText("extensions.saved_plugin_data_format_ba8cab025")
  case "extension_client_data_unknown":return appText("extensions.couldnt_verify_format_saved_plugin_b4f2006b4")
  case "extension_client_data_unavailable":return appText("extensions.time_being_cc8ed7da3")
  case "extension_rollback_audit_unavailable":return appText("extensions.recovery_record_could_ca7ef337a")
  case "extension_rollback_finalization_failed":return appText("extensions.operation_11e5f096e")
  case "dsh_environment_not_ready":return appText("extensions.dsh_compatible_environments_adfabe5d5")
  case "python_environment_not_ready":return appText("extensions.python_environment_needs_ea5e789aa")
  case "unresolved_extension_effect_unknown":return appText("extensions.if_are_unrecognized_plugin_calls_3b0d84acb")
  case "extension_quarantined","plugin_unhandled_error":return appText("extensions.plugin_abnormal_actively_deact_61de533e6")
  case "extension_network_unavailable":return appText("extensions.plugin_connected_a63cb81b5")
  case "extension_network_timeout":return appText("extensions.plugin_network_request_timed_o_3dc67b4cd")
  case "extension_rate_limited":return appText("extensions.plugin_services_being_restrict_362df64e5")
  case "extension_cancelled":return appText("extensions.plugin_operation_cancelled_4c14abbc2")
  case "extension_policy_disabled":return appText("extensions.plugin_disabled_according_78fbcb6c5")
  case "extension_fault_policy_changed":return appText("extensions.downtime_strategy_changed_ad8b6ac17")
  case "extension_fault_policy_unavailable":return appText("extensions.time_being_ae5915948")
  case "live_settings_apply_failed":return appText("extensions.plugin_settings_saved_but_d306c0bd0")
  case "settings_finalization_failed":return appText("extensions.implementation_results_094be1258")
  case "terminal_owner_audit_failed":return appText("extensions.plugin_terminal_attribution_re_55f7443d2")
  case "invocation_finalization_failed":return appText("extensions.result_application_a65501f5d")
  case "extension_integrity_failed","unsafe_extension_directory":return appText("extensions.plugin_content_incomplete_28b5364bf")
  case "extension_recovery_trial_cleanup_failed":return appText("extensions.temporary_document_clean_up_25fae9363")
  case "extension_recovery_trial_unavailable":return appText("extensions.quarantine_test_launch_de29f70df")
  case "trusted_python_recovery_environment_unavailable":return appText("extensions.currently_credible_python_inte_23fcb62df")
  case "extension_recovery_trial_failed":return appText("extensions.plugins_were_activated_a70746d50")
  case "extension_recovery_review_changed","extension_recovery_generation_changed":return appText("extensions.host_plugin_configuration_d3b054c59")
  case "extension_recovery_review_required":return appText("extensions.recheck_plugin_version_8f2189da2")
  case "extension_workers_still_open":return appText("extensions.there_still_back_office_7530c4dd3")
  case "extension_shutdown_admission_failed":return appText("extensions.process_could_4f876d3aa")
  case "extension_shutdown_not_confirmed":return appText("extensions.unable_9a6fbb505")
  case "engine_upgrade_confirmation_required":return appText("extensions.need_confirm_independent_envir_80bcdf1ce")
  case "node_unavailable","dsh_saved_engine_unavailable":return appText("extensions.node_js_path_b66a1d3d4")
  case "compatibility_prepare_failed":return appText("extensions.preparation_complete_check_8360365a8")
  case "compatibility_switch_review_required":return appText("extensions.check_engine_46ed33473")
  case "compatibility_switch_plan_changed":return appText("extensions.change_engine_plugin_71f279739")
  case "compatibility_storage_checkpoint_failed","compatibility_storage_review_unavailable":return appText("extensions.could_save_pre_interchange_60fdff341")
  case "compatibility_storage_recovery_unavailable":return appText("extensions.could_verify_previous_plugin_1c9d65cfd")
  case "compatibility_profile_unsupported":return appText("extensions.repairs_suspended_5f22055d7")
  case "compatibility_profile_stage_failed","compatibility_profile_changed":return appText("extensions.confirm_candidate_information_08ca7bbda")
  case "compatibility_profile_recovery_unavailable","compatibility_profile_unavailable":return appText("extensions.unable_verify_reserved_compati_570fc052e")
  case "compatibility_current_engine_changed","compatibility_saved_identity_changed":return appText("extensions.changes_content_120f306d7")
  case "compatibility_candidate_identity_unavailable","compatibility_candidate_identity_changed":return appText("extensions.could_verify_path_606bb1954")
  case "compatibility_engine_already_selected":return appText("extensions.already_using_selected_engine_992324826")
  case "compatibility_asset_release_unavailable":return appText("extensions.source_selected_c9c83e10b")
  case "compatibility_repair_state_changed":return appText("extensions.state_environment_402a4b80a")
  case "compatibility_engine_not_running":return appText("extensions.open_dsh_compatible_environmen_a587d0255")
  case "compatibility_rollback_unavailable":return appText("extensions.engines_were_previously_unavai_d9c81e16b")
  case "compatibility_transition_unknown":return appText("extensions.switch_also_needs_3ef2c5207")
  case "compatibility_transition_interrupted":return appText("extensions.toggle_interruption_before_set_14339f48c")
  case "compatibility_preparation_interrupted":return appText("extensions.candidate_environment_9638e243d")
  case "compatibility_switch_receipt_unavailable":return appText("extensions.couldnt_record_switch_check_current_f0651933c")
  case "compatibility_transition_history_unavailable":return appText("extensions.unable_read_switch_record_2017802c3")

  case "engine_archive_invalid":return appText("extensions.downloaded_component_902781105")
  case "compatibility_assets_invalid","compatibility_assets_missing":return appText("extensions.compatible_component_integrity_56567ea10")
  case "runtime_directory_unavailable","compatibility_directory_unavailable":return appText("extensions.use_compatible_environment_dir_7a032fa62")
  case "engine_staging_failed","download_staging_failed":return appText("extensions.couldnt_prepare_temporary_files_check_a3e52e2bc")
  case "engine_download_or_digest_failed":return appText("extensions.engine_download_summary_verifi_e0ca21bad")
  case "compatibility_handshake_failed","compatibility_version_mismatch":return appText("extensions.candidate_compatibility_enviro_5788c2b5d")
  case "client_surface_failed":return appText("extensions.plugin_user_interface_error_di_f6d939d90")
  case "host_exited":return appText("extensions.plugin_running_process_exited__708f105c9")
  case "extension_configuration_requires_disable":return appText("extensions.disable_plugin_before_7ecb771e9")
  case "extension_configuration_changed":return appText("extensions.configuration_changed_ab19a0fd0")
  case "extension_version_changed":return appText("extensions.plugin_version_changed_old_ver_755f3ef1e")
  case "extension_chat_workspace_unavailable":return appText("extensions.chat_area_a24577862")
  case "native_helper_context_budget_exceeded":return appText("extensions.mission_statement_exceeds_b9915d5e0")
  case "native_helper_model_or_effort_invalid":return appText("extensions.header_model_reasoning_slot_a9e191d65")
  case "native_helper_request_invalid":return appText("extensions.header_job_model_description_1078b00c6")
  case "native_effect_receipt_unknown","helper_handoff_receipt_unknown":return appText("extensions.result_plugin_124e39afe")
  case "environment_shutdown_receipt_unknown","environment_job_revocation_unknown":return appText("extensions.records_after_compatible_a0ae07291")
  case "invalid_extension_configuration":return appText("extensions.plugin_configuration_must_vali_e324a5d5a")
  case "extension_client_unsupported":return appText("extensions.user_interface_slot_used_952346f79")
  case "extension_client_invalid":return appText("extensions.plugin_user_interface_entry_de_7a1f94e6f")
  case "extension_activation_failed":return appText("extensions.plugin_activation_failed_disab_8dacd3f20")
  case "dsh_version_unsupported","extension_service_unsupported","extension_host_unsupported":return appText("extensions.hosts_services_required_dc3d3e440")
  case "extension_effect_unknown":return appText("extensions.plugin_execution_results_unkno_2afe728e0")
  case "immutable_extension_version_changed":return appText("extensions.content_same_bf717482b")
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
      Text(appText("extensions.plugin_configuration_f78265089")).font(.title2.bold())
      Text("\(row.selected?.manifest.displayName ?? row.package) · \(row.selected?.label ?? row.version)").foregroundStyle(.secondary)
      Text(appText("extensions.configure_local_data_directori_d97da2cdf")).font(.callout).foregroundStyle(.secondary)
      TextEditor(text:$text).font(.system(.body, design: .monospaced)).frame(minHeight:300).border(.quaternary).disabled(busy)
      if !error.isEmpty {Text(error).foregroundStyle(.red).textSelection(.enabled)}
      HStack{Button(appText("extensions.reread_df7392cc9"),action:load).disabled(busy);Spacer();SheetDismissButton(appText("common.cancel"), dismiss: dismiss).disabled(busy);Button(appText("common.save"),action:save).buttonStyle(.borderedProminent).disabled(busy || hash.isEmpty)}
    }.padding(26).frame(width:720,height:520).onAppear(perform:load).onChange(of:store.identityEpoch){_,_ in dismiss()}
  }
  private func reference(_ op:String)->[String:Any]{["op":op,"source":row.source,"package":row.package,"version":row.version]}
  private func load(){busy=true;store.extensionRequest(reference("extensions.config.get"),as:PluginConfiguration.self){r in busy=false;if r.ok,let value=r.data {text=value.config.formatted;hash=value.hash;error=value.active ? appText("extensions.disable_plugin_first_54bcba122"):""}else{hash="";error=extensionReason(r.error ?? appText("extensions.configure_reading_failed_e5ed04984"))}}}
  private func save(){
    guard text.utf8.count<=32768,let bytes=text.data(using:.utf8),let config=(try? JSONSerialization.jsonObject(with:bytes)) as? [String:Any] else{error=appText("extensions.enter_valid_json_object_f44b16e84");return}
    var body=reference("extensions.config.save");body["config"]=config;body["expectedHash"]=hash;busy=true
    store.extensionRequest(body,as:PluginConfiguration.self){r in busy=false;if r.ok{dismiss()}else{error=extensionReason(r.error ?? appText("extensions.configure_save_failed_472c5529b"))}}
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
      Text(appText("extensions.plugin_compatibility_details_945effd87")).font(.title2.bold())
      Text([manifest?.displayName == row.package ? nil : manifest?.displayName, row.package, row.version].compactMap { $0 }.joined(separator: " · ")).foregroundStyle(.secondary)
      Label(row.active ? appText("extensions.plugin_running_1350460c1") : row.selected?.reason.isEmpty == false ? extensionReason(row.selected?.reason ?? "") : appText("extensions.disabled_a8c3698b5"),
            systemImage: row.active ? "checkmark.circle" : "info.circle")
        .padding(16).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          VStack(alignment: .leading, spacing: 5) {
            Text(appText("extensions.source_a488e93d6")).font(.headline)
            Text(verbatim: row.source).font(.caption.monospaced()).textSelection(.enabled)
              .fixedSize(horizontal: false, vertical: true)
          }.frame(maxWidth: .infinity, alignment: .leading)
          GroupBox(appText("extensions.user_interface_contribution_6a56b8900")) {
            VStack(alignment: .leading, spacing: 8) {
              if slots.isEmpty { Text(appText("extensions.version_does_declare_ebf9ca50b")).foregroundStyle(.secondary) }
              ForEach(slots, id: \.self) { slot in Text(slot).font(.system(.body, design: .monospaced)) }
              if slots.contains("conversation.chat.reasoning.body") {
                Text(appText("extensions.translation_provided_f1c43fc9e")).foregroundStyle(.secondary)
              }
              ForEach(contributions.filter { ["sidebar","settings","theme"].contains($0.kind) }) { entry in
                Text([entry.kind, entry.title ?? entry.name ?? entry.id].joined(separator: " · "))
              }
            }.frame(maxWidth: .infinity, alignment: .leading).padding(10)
          }
          GroupBox(appText("extensions.operating_conditions_56d16ea53")) {
            VStack(alignment: .leading, spacing: 8) {
              LabeledContent(appText("extensions.host_d8456739a"), value: manifest?.engines.host ?? appText("catalog.stated_524a0bd8b"))
              if let baseline = manifest?.engines.dsh { LabeledContent(appText("extensions.dsh_baseline_c9666ed7e"), value: baseline) }
              if let capabilities = manifest?.capabilities, !capabilities.isEmpty {
                LabeledContent(appText("extensions.capacity_apply_a6a1d5271"), value: capabilities.joined(separator: appText("common.list_separator")))
              }
              if let reason = row.selected?.reason, !reason.isEmpty { Text(extensionReason(reason)).foregroundStyle(.orange) }
            }.padding(10).frame(maxWidth: .infinity, alignment: .leading)
          }
          GroupBox(appText("extensions.version_837bc9576")) {
            LabeledContent(appText("extensions.client_loading_15c5bfebf"), value: client != nil ? appText("extensions.loaded_6bdcbfd2f") : (row.active ? appText("extensions.active_user_interface_9b7a2fb37") : appText("extensions.unmounted_43523cac4"))).padding(10).frame(maxWidth: .infinity, alignment: .leading)
            if slots.contains("dunlin.workbench") || slots.contains("shell.overlay") {
              Text(appText("extensions.old_version_96e0363a2"))
                .font(.caption).foregroundStyle(.secondary).padding(.horizontal, 10)
            }
          }
        }.textSelection(.enabled)
      }
      HStack {
        Button(appText("extensions.return_plugin_list_64e4a4e78"), action: close).keyboardShortcut(.cancelAction)
        Spacer()
        if let client, row.active {
          let workbench = slots.contains("dunlin.workbench")
          Button(appText("extensions.view_integrated_user_interface_4015cc6b1")) { openSurface(client, chat) }
            .buttonStyle(.borderedProminent)
            .disabled(!workbench && (chat == nil || !slots.contains(where: { ["conversation.composer.dock","conversation.chat.reasoning.body"].contains($0) })))
            .accessibilityIdentifier("plugin.compat.open")
        }
      }
    }.padding(28).frame(width: 690, height: 580)
  }
}
