import AppKit
import SwiftUI

private enum FaultStopResult: String {
  case deactivated
  case hostClosed = "host_closed"
  case unconfirmed

  var label: String {
    switch self {
    case .deactivated: return "宿主确认插件已停用"
    case .hostClosed: return "已关闭宿主通道"
    case .unconfirmed: return "未确认停止"
    }
  }
}

private enum FaultIsolationResult: String {
  case quarantined
  case held
  case unconfirmed

  var label: String {
    switch self {
    case .quarantined: return "已隔离"
    case .held: return "已阻止自动恢复"
    case .unconfirmed: return "未确认隔离"
    }
  }
}

private extension ExtensionFault {
  var recordedStop: FaultStopResult? { stopResult.flatMap(FaultStopResult.init(rawValue:)) }
  var recordedIsolation: FaultIsolationResult? { isolationResult.flatMap(FaultIsolationResult.init(rawValue:)) }
}
extension ExtensionFault {
  func noticeMessage(for name: String) -> String {
    let subject = "插件“\(name)”"
    let stop: String
    switch recordedStop {
    case .deactivated:
      stop = error == "extension_policy_disabled" ? "已按故障策略停用。" : "发生异常，已停用。"
    case .hostClosed:
      stop = "发生异常，已关闭宿主通道。"
    case .unconfirmed, nil:
      stop = "发生异常，尚未确认停止。"
    }
    switch recordedIsolation {
    case .held: return subject + stop + "已阻止自动恢复。"
    case .unconfirmed: return subject + stop + "尚未确认隔离。"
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
        Button("返回插件",action:onBack)
        Spacer()
        if displayedFaults.count>1 {
          Picker("故障",selection:Binding(get:{selected},set:{selected=$0;error=""})) {
            ForEach(displayedFaults) {item in Text("\(item.package) · #\(item.id)").tag(Optional(item.id))}
          }.frame(maxWidth:420).disabled(loading).accessibilityIdentifier("plugin.fault.selection")
        }
        Button("刷新",action:reload).disabled(loading).accessibilityIdentifier("plugin.fault.refresh")
      }
      if !pageStarts.isEmpty || faultLog?.nextBeforeID != nil || loading {
        HStack {
          if !pageStarts.isEmpty {
            Button("较新的日志") {loadPage(Array(pageStarts.dropLast()))}
              .disabled(loading).accessibilityIdentifier("plugin.fault.previous")
          }
          if let cursor=faultLog?.nextBeforeID {
            Button("更早的日志") {loadPage(pageStarts+[cursor])}
              .disabled(loading).accessibilityIdentifier("plugin.fault.next")
          }
          if loading {ProgressView().controlSize(.small).accessibilityLabel("正在读取错误日志")}
        }
      }
      logStatus
      if let fault {
        VStack(spacing:0) {
          row("插件版本",value:"\(fault.package) · \(fault.version)")
          Divider()
          row("故障版本包摘要",value:fault.packageDigest ?? "故障发生时未记录")
          Divider()
          row("故障时环境",value:faultEnvironment(fault))
          Divider()
          row("关联调用",value:fault.callID ?? "故障发生时未记录")
          Divider()
          row("故障时停止结果",value:fault.recordedStop?.label ?? "故障发生时未记录")
            .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.stop-result")
          Divider()
          row("故障时隔离结果",value:fault.recordedIsolation?.label ?? "故障发生时未记录")
            .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.isolation-result")
          Divider()
          row("当前处理状态",value:version?.quarantined == true ? "已停用 · 等待手动恢复":"故障历史 · 当前状态请查看插件列表")
        }.padding(.horizontal,20).background(store.themeSurface)
        VStack(alignment:.leading,spacing:16) {
          Text("\(Date(timeIntervalSince1970:Double(fault.created)).formatted())  ·  #\(fault.id)")
          Text("\(fault.phase) · \(extensionReason(fault.error))")
          let diagnosticStatus=diagnosticMessage(fault.diagnosticStatus)
          if let status=diagnosticStatus {
            Text(status).accessibilityIdentifier("plugin.fault.diagnostic-status")
          }
          if let diagnostic=fault.diagnostic, !diagnostic.isEmpty {Text(diagnostic)}
          else if diagnosticStatus==nil {
            Text("请通过错误分类与插件版本核对故障。")
          }
        }.font(.system(.body, design: .monospaced)).textSelection(.enabled)
          .foregroundStyle(Color(red:0.84,green:0.88,blue:0.94)).padding(24)
          .frame(maxWidth:.infinity,minHeight:220,alignment:.topLeading)
          .background(Color(red:0.12,green:0.14,blue:0.17),in:RoundedRectangle(cornerRadius:10))
        Text("诊断只显示异常类型和源码位置。环境、关联调用和处置结果来自故障记录。").font(.caption).foregroundStyle(.secondary)
        HStack {
          Spacer()
          Button("预览并导出日志…") {export=TraceExport(text:exportText(fault))}
            .disabled(loading).accessibilityIdentifier("plugin.fault.export")
        }
      } else if error.isEmpty && !loading {ContentUnavailableView("还没有插件错误日志",systemImage:"checkmark.shield")}
      if !error.isEmpty {Text(error).foregroundStyle(.orange)}
    }.onAppear(perform:reload)
      .onChange(of:store.identityEpoch) {_,_ in export=nil;onBack()}
      .sheet(item:$export) {value in PluginFaultExportView(text:value.text)}
  }
  @ViewBuilder private var logStatus:some View {
    if let faultLog, faultLog.rotatedCount>0 || faultLog.captureFailureCount>0 || faultLog.rotationPending {
      VStack(alignment:.leading,spacing:4) {
        if faultLog.rotatedCount>0 {
          Text("已轮转 \(faultLog.rotatedCount) 条故障日志").accessibilityIdentifier("plugin.fault.retention")
        }
        if faultLog.captureFailureCount>0 {
          Text("日志采集失败 \(faultLog.captureFailureCount) 次").accessibilityIdentifier("plugin.fault.capture")
        }
        if faultLog.rotationPending {
          Text("故障日志等待轮转").accessibilityIdentifier("plugin.fault.rotation-pending")
        }
      }.font(.callout).foregroundStyle(.secondary)
    }
  }
  private func diagnosticMessage(_ status:String?)->String? {
    switch status {
    case "oversized": return "诊断超出大小上限，已省略。"
    case "storage_failed": return "诊断保存失败。"
    case "redacted": return "诊断已脱敏，原始内容已隐藏。"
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
      case "node-dsh": return "DSH 兼容宿主"
      case "python": return "Python 宿主"
      case "python-sandboxed": return "沙箱 Python 宿主"
      default: return value
      }
    }
    let generation = fault.environmentGeneration.map { "环境代际 \($0)" }
    let parts = [platform, host, generation].compactMap { $0 }
    return parts.isEmpty ? "故障发生时未记录" : parts.joined(separator: " · ")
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
    guard store.handle != nil else {error="错误日志读取失败，请重试。";return}
    loading=true
    var request:[String:Any]=["op":"extensions.faults","limit":50]
    if let cursor=starts.last {request["beforeID"]=cursor}
    store.extensionRequest(request,as:[ExtensionFault].self) {reply in
      guard reply.ok else {
        if let status=reply.faultLog {
          faultLog=ExtensionFaultLog(nextBeforeID:faultLog?.nextBeforeID,rotatedCount:status.rotatedCount,
            captureFailureCount:status.captureFailureCount,rotationPending:status.rotationPending)
        }
        loading=false;error="错误日志读取失败，请重试。"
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
      if focusedFault==nil {error=reply.ok ? "故障 #\(target) 已无法读取。" : "所选错误日志读取失败，请重试。"}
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
      Text("插件日志导出预览").font(.title2.bold())
      Text("保存前检查插件标识和文件名是否适合分享。这里只导出选中的故障记录。").foregroundStyle(.secondary)
      ScrollView {Text(text).font(.system(.callout, design: .monospaced)).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)}
      HStack {Text(error).foregroundStyle(.orange);Spacer();SheetDismissButton("取消", dismiss: dismiss);Button("保存 JSON…") {save()}.buttonStyle(.borderedProminent)}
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
    if active { return "当前版本已成功激活。" }
    if checked {
      return isolatedRecoveryTrial
        ? "版本内容、依赖和沙箱试启动检查已通过。"
        : "版本内容和依赖已核对。"
    }
    return extensionReason(fault?.error ?? "extension_quarantined")
  }

  var body: some View {
    VStack(alignment:.leading,spacing:18) {
      if logs {
        PluginFaultLogView(onBack:{logs=false},initialFaultID:fault?.id)
      } else {
        Text(row.selected?.manifest.displayName ?? row.package).font(.title2.weight(.semibold))
        Text("插件故障详情 · " + row.version).foregroundStyle(.secondary)
        VStack(alignment:.leading,spacing:6) {
          Text(active ? "已重新启用" : checked ? "检查通过，等待手动启用" : "已自动停用，避免继续出错").font(.headline)
          Text(statusDetail).foregroundStyle(.secondary)
        }.frame(maxWidth:.infinity,alignment:.leading).padding(16)
          .background((active || checked ? store.themeTint : Color.orange).opacity(0.10),in:RoundedRectangle(cornerRadius:10))
        VStack(spacing:0) {
          line("故障编号",fault.map{"#"+String($0.id)} ?? (faultLookup==nil ? "记录暂不可用":"正在读取"));Divider()
          line("发生时间",fault.map{Date(timeIntervalSince1970:Double($0.created)).formatted()} ?? "未读取");Divider()
          line("影响范围",fault.map{phaseName($0.phase)} ?? "未读取");Divider()
          if let fault {
            line("故障时停止结果",fault.recordedStop?.label ?? "故障发生时未记录")
              .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.stop-result")
            Divider()
            line("故障时隔离结果",fault.recordedIsolation?.label ?? "故障发生时未记录")
              .accessibilityElement(children:.combine).accessibilityIdentifier("plugin.fault.isolation-result")
            Divider()
          }
          line("运行状态",active ? "已启用" : "已停用");Divider()
          line("来源",row.source)
        }.padding(.horizontal,16).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
        if !error.isEmpty {Text(error).foregroundStyle(.orange).textSelection(.enabled)}
        Text("重新启用会运行这个版本的激活逻辑。已经失败的命令不会自动重试。").font(.callout).foregroundStyle(.secondary)
        HStack {
          Button("返回插件列表",action:close).disabled(working)
          Button("查看错误日志…"){logs=true}.disabled(working || faultLookup != nil).accessibilityIdentifier("plugin.fault.log")
          Spacer()
          if working {ProgressView().controlSize(.small)}
          if !active {
            Button(checked ? "启用此版本…" : "重新检查版本") {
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
      .alert("启用这个插件版本？",isPresented:$confirming) {
        Button("取消",role:.cancel){}
        Button("信任并启用",action:enable)
      } message:{
        Text("\(row.package) · \(row.version)\n\(extensionEnablePermissionDescription(row.selected?.manifest))")
      }
  }
  private func phaseName(_ phase:String)->String {
    switch phase {
    case "command": return "插件命令"
    case "client", "render": return "插件界面"
    case "startup", "activation": return "启动与激活"
    case "recovery": return "上次未结算的调用"
    case "terminal": return "插件终端"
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
        fault=reply.data?.first{$0.source==row.source && $0.package==row.package && $0.version==row.version}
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
    var request:[String:Any]=["op":op,"source":row.source,"package":row.package,"version":row.version]
    if enable {request["enabled"]=true;request["acceptHostPermissions"]=true}
    store.extensionRequest(request,as:[ExtensionRow].self){reply in
      working=false
      if reply.ok,let updated=reply.data?.first(where:{$0.id==row.id && $0.version==row.version}) {
        checked=updated.selected?.quarantined==false;active=updated.active
        isolatedRecoveryTrial=reply.isolatedRecoveryTrial==true
      }else{
        let code = reply.error ?? "extension_version_changed"
        if !enable && (code == "worker_os_sandbox_unavailable" || code == "invalid_worker_sandbox_roots") {
          error="沙箱试启动失败，插件继续隔离。"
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
