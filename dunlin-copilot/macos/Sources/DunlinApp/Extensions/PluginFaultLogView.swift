import AppKit
import SwiftUI

private enum FaultStopResult: String {
  case deactivated
  case hostClosed = "host_closed"
  case unconfirmed

  var label: String {
    switch self {
    case .deactivated: return appText("plugin_fault_log.host_confirmed_plugin_disabled_4ed1d1af6")
    case .hostClosed: return appText("plugin_fault_log.host_channel_closed_c6cfc133e")
    case .unconfirmed: return appText("plugin_fault_log.confirmed_stop_4cc8006dd")
    }
  }
}

private enum FaultIsolationResult: String {
  case quarantined
  case held
  case unconfirmed

  var label: String {
    switch self {
    case .quarantined: return appText("plugin_fault_log.isolated_0603e9908")
    case .held: return appText("plugin_fault_log.autorestore_blocked_be64fdae8")
    case .unconfirmed: return appText("plugin_fault_log.isolation_confirmed_1445eccf5")
    }
  }
}

private extension ExtensionFault {
  var recordedStop: FaultStopResult? { stopResult.flatMap(FaultStopResult.init(rawValue:)) }
  var recordedIsolation: FaultIsolationResult? { isolationResult.flatMap(FaultIsolationResult.init(rawValue:)) }
}
extension ExtensionFault {
  func noticeMessage(for name: String) -> String {
    let subject = appText("plugin_fault_log.plugin_111bd038b", "\(name)")
    let stop: String
    switch recordedStop {
    case .deactivated:
      stop = error == "extension_policy_disabled" ? appText("plugin_fault_log.disabled_following_failure_pol_a99a1177c") : appText("plugin_fault_log.unusual_disabled_b337bfa04")
    case .hostClosed:
      stop = appText("plugin_fault_log.anomaly_occurred_c33866956")
    case .unconfirmed, nil:
      stop = appText("plugin_fault_log.anomaly_occurred_732a024a3")
    }
    switch recordedIsolation {
    case .held: return subject + stop + appText("plugin_fault_log.auto_recovery_prevented_3e139ea87")
    case .unconfirmed: return subject + stop + appText("plugin_fault_log.segregation_yet_e6a00e991")
    case .quarantined, nil: return subject + stop
    }
  }
}

struct PluginFaultLogView:View {
  @EnvironmentObject var store:WorkspaceStore
  let onBack:()->Void
  var initialFaultID:Int64?=nil
  @State private var faults:[ExtensionFault]=[]
  @State private var packages:[ExtensionRow]=[]
  @State private var selected:Int64?
  @State private var focusedFault:ExtensionFault?
  @State private var pageStarts:[Int64]=[]
  @State private var faultLog:ExtensionFaultLog?
  @State private var loading=false
  @State private var error=""
  @State private var export:TraceExport?
  private var displayedFaults:[ExtensionFault] {
    if let focusedFault, !faults.contains(where:{$0.id==focusedFault.id}) {return [focusedFault]+faults}
    return faults
  }
  private var fault: ExtensionFault? {
    guard let selected else { return displayedFaults.first }
    return displayedFaults.first { $0.id == selected }
  }
  private var version:ExtensionVersion? {
    guard let fault else{return nil}
    return packages.first{$0.source==fault.source && $0.package==fault.package}?.versions.first{$0.version==fault.version}
  }
  var body:some View {
    VStack(alignment:.leading,spacing:28) {
      HStack {
        Button(appText("plugin_fault_log.return_plugin_1ac4b7303"),action:onBack)
        Spacer()
        if displayedFaults.count>1 {
          Picker(appText("plugin_fault_log.fault_5a0cc6c04"),selection:Binding(get:{selected},set:{selected=$0;error=""})) {
            ForEach(displayedFaults) {item in Text("\(item.package) · #\(item.id)").tag(Optional(item.id))}
          }.frame(maxWidth:420).disabled(loading).accessibilityIdentifier("plugin.fault.selection")
        }
        Button(appText("common.refresh"),action:reload).disabled(loading).accessibilityIdentifier("plugin.fault.refresh")
      }
      if !pageStarts.isEmpty || faultLog?.nextBeforeID != nil || loading {
        HStack {
          if !pageStarts.isEmpty {
            Button(appText("plugin_fault_log.newer_log_1991f03ea")) {loadPage(Array(pageStarts.dropLast()))}
              .disabled(loading).accessibilityIdentifier("plugin.fault.previous")
          }
          if let cursor=faultLog?.nextBeforeID {
            Button(appText("plugin_fault_log.early_logs_b011c3184")) {loadPage(pageStarts+[cursor])}
              .disabled(loading).accessibilityIdentifier("plugin.fault.next")
          }
          if loading {ProgressView().controlSize(.small).accessibilityLabel(appText("plugin_fault_log.reading_error_logs_cb4665146"))}
        }
      }
      logStatus
      if let fault {
        VStack(spacing:0) {
          row(appText("plugin_fault_log.plugin_version_ec479f340"),value:"\(fault.package) · \(fault.version)")
          Divider()
          row(appText("plugin_fault_log.bad_version_package_summary_4622a4862"),value:fault.packageDigest ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
          Divider()
          row(appText("plugin_fault_log.environment_event_8c873d635"),value:faultEnvironment(fault))
          Divider()
          row(appText("plugin_fault_log.association_call_fd8e9edd8"),value:fault.callID ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
          Divider()
          row(appText("plugin_fault_log.stop_results_fault_e89aeb8fc"),value:fault.recordedStop?.label ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
            .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.stop-result")
          Divider()
          row(appText("plugin_fault_log.isolation_case_failure_a9293be05"),value:fault.recordedIsolation?.label ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
            .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.isolation-result")
          Divider()
          row(appText("plugin_fault_log.processing_status_732bd0e23"),value:version?.quarantined == true ? appText("plugin_fault_log.disabled_waiting_manual_recove_19b9d3574"):appText("plugin_fault_log.bad_history_status_check_a94745f03"))
        }.padding(.horizontal,20).background(store.themeSurface)
        VStack(alignment:.leading,spacing:16) {
          Text("\(Date(timeIntervalSince1970:Double(fault.created)).formatted())  ·  #\(fault.id)")
          Text("\(fault.phase) · \(extensionReason(fault.error))")
          let diagnosticStatus=diagnosticMessage(fault.diagnosticStatus)
          if let status=diagnosticStatus {
            Text(status).accessibilityIdentifier("plugin.fault.diagnostic-status")
          }
          if let diagnostic=fault.diagnostic, !diagnostic.isEmpty {
            // 只翻译宿主明确生成的 WebKit 诊断，第三方原文与导出的排错记录不变。
            Text(appSourceKey(diagnostic) == "plugin_client.web_fault" ? appText("plugin_client.web_fault") : diagnostic)
          }
          else if diagnosticStatus==nil {
            Text(appText("plugin_fault_log.check_failure_0be089393"))
          }
        }.font(.system(.body, design: .monospaced)).textSelection(.enabled)
          .foregroundStyle(Color(red:0.84,green:0.88,blue:0.94)).padding(24)
          .frame(maxWidth:.infinity,minHeight:220,alignment:.topLeading)
          .background(Color(red:0.12,green:0.14,blue:0.17),in:RoundedRectangle(cornerRadius:10))
        Text(appText("plugin_fault_log.diagnosis_shows_only_897450f4e")).font(.caption).foregroundStyle(.secondary)
        HStack {
          Spacer()
          Button(appText("plugin_fault_log.preview_export_log_58c2e57c0")) {export=TraceExport(text:exportText(fault))}
            .disabled(loading).accessibilityIdentifier("plugin.fault.export")
        }
      } else if error.isEmpty && !loading {ContentUnavailableView(appText("plugin_fault_log.plugin_error_log_254602059"),systemImage:"checkmark.shield")}
      if !error.isEmpty {Text(error).foregroundStyle(.orange)}
    }.onAppear(perform:reload)
      .onChange(of:store.identityEpoch) {_,_ in export=nil;onBack()}
      .sheet(item:$export) {value in PluginFaultExportView(text:value.text)}
  }
  @ViewBuilder private var logStatus:some View {
    if let faultLog, faultLog.rotatedCount>0 || faultLog.captureFailureCount>0 || faultLog.rotationPending {
      VStack(alignment:.leading,spacing:4) {
        if faultLog.rotatedCount>0 {
          Text(appText("plugin_fault_log.rounded_malfunction_logs_dce6c254a", "\(faultLog.rotatedCount)")).accessibilityIdentifier("plugin.fault.retention")
        }
        if faultLog.captureFailureCount>0 {
          Text(appText("plugin_fault_log.log_collection_failed_times_9a74377b1", "\(faultLog.captureFailureCount)")).accessibilityIdentifier("plugin.fault.capture")
        }
        if faultLog.rotationPending {
          Text(appText("plugin_fault_log.malfunction_log_waiting_67f10b578")).accessibilityIdentifier("plugin.fault.rotation-pending")
        }
      }.font(.callout).foregroundStyle(.secondary)
    }
  }
  private func diagnosticMessage(_ status:String?)->String? {
    switch status {
    case "oversized": return appText("plugin_fault_log.diagnosis_exceeded_size_e8c0489ee")
    case "storage_failed": return appText("plugin_fault_log.diagnosis_storage_failed_f92e9ed93")
    case "redacted": return appText("plugin_fault_log.diagnosis_dissensitized_7b615290f")
    default: return nil
    }
  }
  private func row(_ title:String,value:String)->some View {
    HStack(alignment:.top,spacing:24) {Text(title).fontWeight(.medium);Spacer();Text(value).font(.callout).foregroundStyle(.secondary).textSelection(.enabled).multilineTextAlignment(.trailing).fixedSize(horizontal:false,vertical:true)}.padding(.vertical,14)
  }
  private func faultEnvironment(_ fault: ExtensionFault) -> String {
    let platform = fault.platform.map { $0 == "macos" ? "macOS" : $0 }
    let host = fault.host.map { value in
      switch value {
      case "node-dsh": return appText("plugin_fault_log.dsh_compatible_host_aaace94ab")
      case "python": return appText("plugin_fault_log.python_host_2f5224462")
      case "python-sandboxed": return appText("plugin_fault_log.sandbox_python_host_8e96ee6a4")
      default: return value
      }
    }
    let generation = fault.environmentGeneration.map { appText("plugin_fault_log.environmental_intergenerationa_efe0b92d3", "\($0)") }
    let parts = [platform, host, generation].compactMap { $0 }
    return parts.isEmpty ? appText("plugin_fault_log.recorded_time_b8f4065dd") : parts.joined(separator: " · ")
  }
  private func reload() {
    guard !loading else{return}
    loadPage(pageStarts,selecting:selected ?? initialFaultID)
    store.extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self) {r in
      if r.ok {packages=r.data ?? []}
    }
  }
  private func loadPage(_ starts:[Int64],selecting target:Int64?=nil) {
    guard !loading else{return}
    error=""
    guard store.handle != nil else {error=appText("plugin_fault_log.error_log_reading_failed_71c94146e");return}
    loading=true
    var request:[String:Any]=["op":"extensions.faults","limit":50]
    if let cursor=starts.last {request["beforeID"]=cursor}
    store.extensionRequest(request,as:[ExtensionFault].self) {reply in
      guard reply.ok else {
        if let status=reply.faultLog {
          faultLog=ExtensionFaultLog(nextBeforeID:faultLog?.nextBeforeID,rotatedCount:status.rotatedCount,
            captureFailureCount:status.captureFailureCount,rotationPending:status.rotationPending)
        }
        loading=false;error=appText("plugin_fault_log.error_log_reading_failed_71c94146e")
        return
      }
      pageStarts=starts;faultLog=reply.faultLog;faults=reply.data ?? [];focusedFault=nil
      if let target, !faults.contains(where:{$0.id==target}) {
        selected=target
        findFault(target)
      } else {
        selected=target ?? faults.first?.id
        loading=false
      }
    }
  }
  private func findFault(_ target:Int64) {
    store.extensionRequest(["op":"extensions.faults","faultID":target],as:[ExtensionFault].self) {reply in
      focusedFault=reply.ok ? reply.data?.first(where:{$0.id==target}) : nil
      selected=target
      if focusedFault==nil {error=reply.ok ? appText("plugin_fault_log.readable_b811243ca", "\(target)") : appText("plugin_fault_log.couldnt_read_error_log_try_e50e3d7bd")}
      loading=false
    }
  }
  private func exportText(_ fault:ExtensionFault)->String {
    var data:[String:Any]=["fault":fault.id,"package":fault.package,"version":fault.version,"packageDigest":fault.packageDigest ?? "","phase":fault.phase,"error":fault.error,"created":fault.created,"diagnostic":fault.diagnostic ?? ""]
    if let platform = fault.platform { data["platform"] = platform }
    if let host = fault.host { data["host"] = host }
    if let generation = fault.environmentGeneration { data["environmentGeneration"] = generation }
    if let callID = fault.callID { data["callID"] = callID }
    if let stop = fault.recordedStop { data["stopResult"] = stop.rawValue }
    if let isolation = fault.recordedIsolation { data["isolationResult"] = isolation.rawValue }
    if let status=fault.diagnosticStatus, diagnosticMessage(status) != nil {data["diagnosticStatus"]=status}
    return (try? JSONSerialization.data(withJSONObject:data,options:[.prettyPrinted,.sortedKeys])).flatMap{String(data:$0,encoding:.utf8)} ?? "{}"
  }
}
private struct PluginFaultExportView:View {
  let text:String
  @Environment(\.dismiss) private var dismiss
  @State private var error=""
  var body:some View {
    VStack(alignment:.leading,spacing:20) {
      Text(appText("plugin_fault_log.plugin_log_export_preview_9ad2efbc1")).font(.title2.bold())
      Text(appText("plugin_fault_log.check_whether_plugin_identific_fcab64eb5")).foregroundStyle(.secondary)
      ScrollView {Text(text).font(.system(.callout, design: .monospaced)).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)}
      HStack {Text(error).foregroundStyle(.orange);Spacer();SheetDismissButton(appText("common.cancel"), dismiss: dismiss);Button(appText("trajectory.save_json_3660d71ac")) {save()}.buttonStyle(.borderedProminent)}
    }.padding(24).frame(width:780,height:600)
  }
  private func save() {
    let panel=NSSavePanel();panel.nameFieldStringValue="dunlin-plugin-fault.json"
    guard panel.runModal() == .OK,let url=panel.url else{return}
    do {try Data(text.utf8).write(to:url,options:.atomic);dismiss()}catch{self.error=error.localizedDescription}
  }
}

struct PluginFaultDetail: View {
  @EnvironmentObject var store: WorkspaceStore
  let row: ExtensionRow
  // 失败的升级可能已回到旧版本。诊断、复检与启用始终使用用户点选的版本。
  var candidate: ExtensionVersion? = nil
  private var target: ExtensionVersion? { candidate ?? row.selected }
  private var version: String { target?.version ?? row.version }
  let close: () -> Void
  @State private var fault: ExtensionFault?
  @State private var error = ""
  @State private var checked = false
  @State private var isolatedRecoveryTrial = false
  @State private var active = false
  @State private var working = false
  @State private var confirming = false
  @State private var logs = false
  @State private var faultLookup: UUID?

  private var statusDetail: String {
    if active { return appText("plugin_fault_log.version_af03ad935") }
    if checked {
      return isolatedRecoveryTrial
        ? appText("plugin_fault_log.version_content_dependence_san_af6fe10df")
        : appText("plugin_fault_log.version_content_reliance_check_2e0fd46ad")
    }
    return extensionReason(fault?.error ?? "extension_quarantined")
  }

  var body: some View {
    VStack(alignment:.leading,spacing:18) {
      if logs {
        PluginFaultLogView(onBack:{logs=false},initialFaultID:fault?.id)
      } else {
        Text(target?.manifest.displayName ?? row.package).font(.title2.weight(.semibold))
        Text(appText("plugin_fault_log.plugin_failure_details_b4b95f8c0") + version).foregroundStyle(.secondary)
        VStack(alignment:.leading,spacing:6) {
          Text(active ? appText("plugin_fault_log.reabled_ce781ce69") : checked ? appText("plugin_fault_log.check_passed_waiting_manual_6b35aebcd") : appText("plugin_fault_log.auto_disable_avoid_further_e91c7af35")).font(.headline)
          Text(statusDetail).foregroundStyle(.secondary)
        }.frame(maxWidth:.infinity,alignment:.leading).padding(16)
          .background((active || checked ? store.themeTint : Color.orange).opacity(0.10),in:RoundedRectangle(cornerRadius:10))
        VStack(spacing:0) {
          line(appText("plugin_fault_log.fault_number_5ed8037ff"),fault.map{"#"+String($0.id)} ?? (faultLookup==nil ? appText("plugin_fault_log.records_available_83cfd20ae"):appText("plugin_fault_log.reading_2d1341db7")));Divider()
          line(appText("plugin_fault_log.time_occurrence_81a54d6ed"),fault.map{Date(timeIntervalSince1970:Double($0.created)).formatted()} ?? appText("plugin_fault_log.unread_3b3307980"));Divider()
          line(appText("plugin_fault_log.scope_impact_3a76ebfb6"),fault.map{phaseName($0.phase)} ?? appText("plugin_fault_log.unread_3b3307980"));Divider()
          if let fault {
            line(appText("plugin_fault_log.stop_results_fault_e89aeb8fc"),fault.recordedStop?.label ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
              .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.stop-result")
            Divider()
            line(appText("plugin_fault_log.isolation_case_failure_a9293be05"),fault.recordedIsolation?.label ?? appText("plugin_fault_log.recorded_time_b8f4065dd"))
              .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.isolation-result")
            Divider()
          }
          line(appText("plugin_fault_log.run_status_e46b0272b"),active ? appText("interface.active") : appText("extensions.disabled_a8c3698b5"));Divider()
          line(appText("extensions.source_a488e93d6"),row.source)
        }.padding(.horizontal,16).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
        if !error.isEmpty {Text(error).foregroundStyle(.orange).textSelection(.enabled)}
        Text(appText("plugin_fault_log.re_enables_active_logic_43630f560")).font(.callout).foregroundStyle(.secondary)
        HStack {
          Button(appText("extensions.return_plugin_list_64e4a4e78"),action:close).disabled(working)
          Button(appText("plugin_fault_log.view_error_log_adc630752")){logs=true}.disabled(working || faultLookup != nil).accessibilityIdentifier("plugin.fault.log")
          Spacer()
          if working {ProgressView().controlSize(.small)}
          if !active {
            Button(checked ? appText("plugin_fault_log.enable_version_018307868") : appText("plugin_fault_log.recheck_version_facf6ada1")) {
              if checked {confirming=true} else {check()}
            }.buttonStyle(.borderedProminent).disabled(working)
              .accessibilityIdentifier(checked ? "plugin.fault.enable":"plugin.fault.recheck")
          }
        }
      }
    }.padding(24).frame(width:660).interactiveDismissDisabled(working)
      .onAppear(perform:loadFault)
      .onDisappear {faultLookup=nil}
      .onChange(of:store.identityEpoch) {_,_ in close()}
      .alert(appText("plugin_fault_log.enable_plugin_version_e11bcfc05"),isPresented:$confirming) {
        Button(appText("common.cancel"),role:.cancel){}
        Button(appText("extensions.trust_enable_ae3e9f542"),action:enable)
      } message:{
        Text("\(row.package) · \(version)\n\(extensionEnablePermissionDescription(target?.manifest))")
      }
  }
  private func phaseName(_ phase:String)->String {
    switch phase {
    case "command": return appText("plugin_fault_log.plugin_command_c5f868df9")
    case "client", "render": return appText("plugin_fault_log.plugin_user_interface_6ed5b4df5")
    case "startup", "activation": return appText("plugin_fault_log.activate_activate_2b3102fdf")
    case "recovery": return appText("plugin_fault_log.last_unliquidated_call_4548d051e")
    case "terminal": return appText("plugin_fault_log.plugin_terminal_50463a6b9")
    default: return phase
    }
  }
  private func line(_ title:String,_ detail:String)->some View {
    HStack {Text(title).fontWeight(.medium);Spacer();Text(detail).foregroundStyle(.secondary).textSelection(.enabled)}
      .padding(.vertical,10)
  }
  private func loadFault(){
    fault=nil
    guard store.handle != nil else{return}
    let lookup=UUID()
    faultLookup=lookup
    loadFault(beforeID:nil,lookup:lookup)
  }
  private func loadFault(beforeID:Int64?,lookup:UUID) {
    var request:[String:Any]=["op":"extensions.faults"]
    if let beforeID {request["beforeID"]=beforeID}
    store.extensionRequest(request,as:[ExtensionFault].self){reply in
      guard faultLookup==lookup else{return}
      if reply.ok {
        fault=reply.data?.first{$0.source==row.source && $0.package==row.package && $0.version==version}
        if fault==nil, let next=reply.faultLog?.nextBeforeID, beforeID.map({next<$0}) ?? true {
          loadFault(beforeID:next,lookup:lookup)
          return
        }
      } else if error.isEmpty {
        error=extensionReason(reply.error ?? "storage_error")
      }
      faultLookup=nil
    }
  }
  private func change(_ op:String,enable:Bool) {
    guard !working else {return}
    working=true;error=""
    var request:[String:Any]=["op":op,"source":row.source,"package":row.package,"version":version]
    if enable {request["enabled"]=true;request["acceptHostPermissions"]=true}
    store.extensionRequest(request,as:[ExtensionRow].self){reply in
      working=false
      if reply.ok, let updated = reply.data?.first(where: { $0.id == row.id }),
         let reviewed = updated.versions.first(where: { $0.version == version && $0.digest == target?.digest }),
         !enable || updated.version == version {
        checked = !reviewed.quarantined
        active = updated.version == version && updated.active
        isolatedRecoveryTrial=reply.isolatedRecoveryTrial==true
      }else{
        let code = reply.error ?? "extension_version_changed"
        if !enable && (code == "worker_os_sandbox_unavailable" || code == "invalid_worker_sandbox_roots") {
          error=appText("plugin_fault_log.sandbox_test_failed_6e7e17a7f")
        } else {
          error=extensionReason(code)
        }
        checked=false;active=false;loadFault()
      }
      store.refreshThemes()
    }
  }
  private func check(){change("extensions.recover",enable:false)}
  private func enable(){change("extensions.bind",enable:true)}
}
