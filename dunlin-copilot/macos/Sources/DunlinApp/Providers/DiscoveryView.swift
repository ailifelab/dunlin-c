import SwiftUI
import CryptoKit
import UniformTypeIdentifiers

// 摘要和提交内容共用同一份字节，确认期间替换文件不会改变导入结果。
private struct CommunityImport: Identifiable {
  let id: String
  let index: String
  let digest: String
  var request: [String:String] { ["op":"catalog.community.import","id":id,"index":index] }

  init?(id:String, file:URL) throws {
    let limit = 1 << 20
    guard try file.resourceValues(forKeys:[.isRegularFileKey]).isRegularFile == true else { return nil }
    let handle = try FileHandle(forReadingFrom:file)
    defer { try? handle.close() }
    guard let bytes = try handle.read(upToCount:limit + 1), !bytes.isEmpty,
          bytes.count <= limit, !bytes.contains(0),
          let text = String(data:bytes,encoding:.utf8) else { return nil }
    self.id = id
    index = text
    digest = SHA256.hash(data:bytes).map { String(format:"%02x",$0) }.joined()
  }
}

private struct CommunityEntry:Decodable,Identifiable {
  var id:String {name+url}
  let name:String;let title:String;let description:String;let url:String;let compatibilityReason:String?
}
private struct CommunitySource:Decodable,Identifiable {
  let id:String;let title:String;let url:String;let updatedAt:Int64;let entries:[CommunityEntry]
}
/// Only presents C-owned data-only indexes. Upstream commands never enter execution.
struct DiscoveryView:View {
  var canInstall=false
  @EnvironmentObject var store:WorkspaceStore
  @State private var sources:[CommunitySource]=[]
  @State private var inventory: [ExtensionRow] = []
  @State private var busy=false
  @State private var error=""
  @State private var adding=false
  @State private var title=""
  @State private var url=""
  var query = ""
  @State private var expanded: Set<String> = []
  @State private var collapsedResults: Set<String> = []
  @State private var message = ""
  @State private var installing:CommunityEntry?
  @State private var preview:CommunityEntry?
  @State private var version=""
  @State private var versionError=""
  @State private var availableVersions:[String]=[]
  @State private var cancellation:Callbacks?
  var body:some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("discovery.community_plugin_index_8cfd0b696")).font(.headline)
        Spacer()
        Button(appText("extensions.reread_df7392cc9"), action: reload).disabled(busy)
        Button(appText("discovery.add_index_29543d3d0")) { adding = true }.disabled(busy)
          .accessibilityIdentifier("community.add")
      }
      Text(appText("discovery.sync_only_updates_local_2a1ce5843"))
        .font(.callout).foregroundStyle(.secondary)
      if !error.isEmpty { Label(error, systemImage: "exclamationmark.triangle").foregroundStyle(.orange).font(.callout) }
      if !message.isEmpty { Label(message, systemImage: "checkmark.circle").foregroundStyle(.secondary) }
      if busy { HStack { ProgressView().controlSize(.small); Text(appText("discovery.processing_d3d21191f")); Button(appText("common.cancel")) { cancellation?.cancel() } } }
      if !busy && sources.isEmpty && error.isEmpty { Text(appText("discovery.there_community_index_6568d076d")).foregroundStyle(.secondary) }
      ForEach(sources) { source in
        let entries = source.entries.filter { query.isEmpty ||
          ($0.title + $0.description + $0.name).localizedCaseInsensitiveContains(query) }
        VStack(alignment: .leading, spacing: 10) {
          HStack(spacing: 12) {
            Button { toggle(source.id) } label: {
              HStack(spacing: 10) {
                Image(systemName: showing(source.id) ? "chevron.down" : "chevron.right")
                  .font(.caption.bold()).frame(width: 12)
                VStack(alignment: .leading, spacing: 4) {
                  Text(source.title).font(.body.weight(.semibold))
                  Text(source.updatedAt == 0 ? appText("discovery.not_synced_yet_439e864e8") :
                       appText("discovery.items_29a167472", "\(entries.count)") + Date(timeIntervalSince1970: Double(source.updatedAt)).formatted())
                    .font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
              }.contentShape(Rectangle())
            }.buttonStyle(.plain).accessibilityIdentifier("community.source." + source.id)
            Button(appText("discovery.sync_dcfe516d1")) { request(["op":"catalog.community.sync", "id":source.id]) }
              .disabled(busy).accessibilityIdentifier("community.sync." + source.id)
          }
          if showing(source.id) {
            HStack {
              Text(source.url).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                .truncationMode(.middle).textSelection(.enabled).help(source.url)
              Spacer()
              Button(appText("discovery.import_1b9818e1a")) { importIndex(source) }.disabled(busy)
                .accessibilityIdentifier("community.import." + source.id)
              Button(appText("mcpsettings.remove_6135d4159"), role: .destructive) { request(["op":"catalog.community.remove","id":source.id]) }
                .disabled(busy).accessibilityIdentifier("community.remove." + source.id)
            }
            if entries.isEmpty {
              Text(source.entries.isEmpty ? appText("discovery.sync_index_first_bb41ff8cc") : appText("discovery.eligible_plugins_available_b77a7a928"))
                .font(.callout).foregroundStyle(.secondary)
            }
            ForEach(entries) { entry in
              Divider()
              entryView(entry, source: source.id)
            }
          }
        }.padding(16).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      }
    }.onAppear(perform:reload).onDisappear{cancellation?.cancel()}
      .onChange(of: query) { _,_ in collapsedResults.removeAll() }
      .onChange(of:store.identityEpoch){_,_ in cancellation?.cancel();busy=false;sources=[];inventory=[];error="";message="";expanded=[];collapsedResults=[];preview=nil;installing=nil;availableVersions=[];version="";reload()}
      .sheet(isPresented:$adding) {
        VStack(alignment:.leading,spacing:16) {
          Text(appText("discovery.add_community_index_fe0d724f0")).font(.title2.bold())
          Text(appText("discovery.use_https_json_addresses_247ae7a9d")).font(.callout).foregroundStyle(.secondary)
          TextField(appText("catalog.source_name_f5a07dbcf"),text:$title).accessibilityIdentifier("community.title");TextField(appText("discovery.https_json_address_ea9541627"),text:$url).accessibilityIdentifier("community.url")
          HStack {Spacer();Button(appText("common.cancel")){adding=false};Button(appText("discovery.add_7a8a11ead")){adding=false;request(["op":"catalog.community.add","id":UUID().uuidString,"title":title,"url":url]);title="";url=""}.disabled(title.isEmpty || !url.hasPrefix("https://"))}
        }.textFieldStyle(.roundedBorder).padding(24).frame(width:520)
      }
      .sheet(item:$preview) { entry in
        VStack(alignment:.leading,spacing:18) {
          Text(entry.title).font(.title2.weight(.semibold))
          if !entry.description.isEmpty {Text(entry.description)}
          LabeledContent(appText("discovery.npm_package_name_a6f871af1"),value:entry.name)
          if let link=URL(string:entry.url),link.scheme=="https" {LabeledContent(appText("discovery.source_items_c13c8569f")){Link(link.absoluteString,destination:link)}}
          if let reason=entry.compatibilityReason,!reason.isEmpty {Text(reason).foregroundStyle(.secondary)}
          Label(canInstall ? appText("discovery.unverified_versions_carefully__7ed806b62") : appText("discovery.compatibility_environment_6dffdcacd"),systemImage:"info.circle").font(.callout)
          HStack{Spacer();Button(appText("common.done")){preview=nil}.keyboardShortcut(.cancelAction)}
        }.padding(24).frame(width:520)
      }
      .sheet(item:$installing){entry in
        VStack(alignment:.leading,spacing:16){
          Text(appText("discovery.download_cc0d89836", "\(entry.title)")).font(.title2.bold())
          Text(appText("discovery.unverified_versions_carefully__1f8094f76")).font(.callout).foregroundStyle(.secondary)
          if let reason = entry.compatibilityReason, !reason.isEmpty {
            Text(reason).font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
          }
          Picker(appText("discovery.released_f31ec1480"),selection:$version){Text(appText("discovery.select_version_06ad30422")).tag("");ForEach(availableVersions,id:\.self){Text($0).tag($0)}}
            .accessibilityIdentifier("community.versions")
          if !canInstall { Text(appText("discovery.query_version_enable_validate_49bf21711")).foregroundStyle(.orange) }
          if availableVersions.isEmpty {Text(versionError.isEmpty ? appText("discovery.reading_npm_version_b50fc0c07") : versionError).foregroundStyle(.secondary).font(.caption)}
          HStack{Spacer();Button(appText("common.cancel")){installing=nil};Button(appText("discovery.download_installation_9b393d495")){install(entry);installing=nil}.disabled(version.isEmpty || !canInstall || busy).accessibilityIdentifier("community.confirm")}
        }.padding(24).frame(width:520)
      }
  }
  private func showing(_ source: String) -> Bool {
    query.isEmpty ? expanded.contains(source) : !collapsedResults.contains(source)
  }

  private func toggle(_ source: String) {
    if query.isEmpty {
      if !expanded.insert(source).inserted { expanded.remove(source) }
    } else if !collapsedResults.insert(source).inserted {
      collapsedResults.remove(source)
    }
  }

  private func entryView(_ entry: CommunityEntry, source: String) -> some View {
    let local = inventory.first { $0.source == "npm:" + entry.name && $0.package == entry.name }
    return HStack(spacing: 12) {
      VStack(alignment: .leading, spacing: 5) {
        HStack {
          Text(entry.title).font(.body.weight(.medium))
          if let installed = local?.selected {
            Label(appText("discovery.downloaded_7ed011efa") + (installed.manifest.upstreamVersion ?? installed.version),
                  systemImage: "checkmark.circle").font(.caption).foregroundStyle(.secondary)
          }
        }
        if entry.name != entry.title { Text(entry.name).font(.caption.monospaced()).foregroundStyle(.secondary) }
        if !entry.description.isEmpty {
          Text(entry.description).font(.callout).foregroundStyle(.secondary).lineLimit(2).help(entry.description)
        }
      }.frame(maxWidth: .infinity, alignment: .leading)
      Button(appText("catalog.details_2872b73ac")) { preview = entry }.accessibilityIdentifier("community.detail." + source + "." + entry.name)
      Button(canInstall && local == nil ? appText("discovery.download_install_b46a974bc") : appText("discovery.view_version_269f2fd0a")) { chooseVersion(entry) }.disabled(busy)
        .accessibilityIdentifier("community.download." + source + "." + entry.name)
    }.padding(.vertical, 4)
  }

  private func importIndex(_ source:CommunitySource) {
    let epoch = store.identityEpoch
    let panel = NSOpenPanel()
    panel.allowedContentTypes = [.json]
    panel.message = appText("discovery.select_community_index_json_ma_87692438e")
    guard panel.runModal() == .OK, let url = panel.url, epoch == store.identityEpoch else { return }
    guard let input = try? CommunityImport(id:source.id,file:url) else {
      error = appText("discovery.could_read_index_b8c9546ae")
      return
    }
    let alert = NSAlert()
    alert.messageText = appText("discovery.replace_local_cache_source_c1ae498e5")
    alert.informativeText = appText("discovery.sha_check_summary_abcf44d47", "\(source.title)", "\(source.id)", "\(source.url)", "\(url.lastPathComponent)", "\(input.digest)")
    alert.addButton(withTitle:appText("common.cancel"))
    alert.addButton(withTitle:appText("discovery.import_576d81bb0"))
    guard alert.runModal() == .alertSecondButtonReturn, epoch == store.identityEpoch,
          sources.contains(where: { $0.id == source.id && $0.url == source.url }) else { return }
    request(input.request)
  }
  private func chooseVersion(_ entry:CommunityEntry) {
    version="";versionError="";availableVersions=[];installing=entry
    store.catalogRequest(["op":"catalog.npm.versions","repository":entry.url,"package":entry.name],as:[String].self){reply in
      guard installing?.id==entry.id else{return}
      availableVersions=reply.data ?? [];version=availableVersions.first ?? ""
      if !reply.ok {versionError=packageError(reply.error)}
      else if availableVersions.isEmpty {versionError=appText("discovery.release_version_available_511df6c06")}
    }
  }
  private func packageError(_ code:String?)->String {
    switch code {
    case "npm_repository_mismatch": return appText("discovery.warehouse_registered_5a55cfca4")
    case "npm_package_or_version_unsupported": return appText("discovery.index_entry_does_2ef25ad47")
    case "npm_version_not_found": return appText("discovery.npm_did_publish_d7eb0d0e4")
    default: return appText("discovery.couldnt_read_release_information_4880b9c12", "\(code ?? appText("discovery.unknown_error_13a46616e"))")
    }
  }
  private func install(_ entry:CommunityEntry){
    busy=true;error="";message="";let box=Callbacks();cancellation=box
    store.catalogRequest(["op":"catalog.npm.install","repository":entry.url,"package":entry.name,"version":version],as:[ExtensionRow].self,cancel:box){reply in
      busy=false;cancellation=nil
      if reply.ok {
        if let updated = reply.data { inventory = updated }
        message = appText("discovery.downloaded_go_950fd7dc9", "\(entry.name)", "\(version)")
      } else {
        error = appText("discovery.installation_completed_b131240cd") + extensionReason(reply.error ?? appText("discovery.unknown_error_13a46616e"))
      }
    }
  }
  private func reload() {
    request(["op":"catalog.community.list"])
    store.extensionRequest(["op": "extensions.list"], as: [ExtensionRow].self) { reply in
      inventory = reply.data ?? []
    }
  }
  private func request(_ body:[String:Any]) {
    guard !busy else{return};busy=true;error="";message="";let box=Callbacks();cancellation=box
    store.catalogRequest(body,as:[CommunitySource].self,cancel:box) {reply in
      busy=false;cancellation=nil
      if reply.ok {
        sources = reply.data ?? []
        if let id = body["id"] as? String, let op = body["op"] as? String {
          collapsedResults.remove(id)
          if op == "catalog.community.remove" { expanded.remove(id) }
          else { expanded.insert(id) }
        }
      }
      else {
        if body["op"] as? String == "catalog.community.list" {sources=[]}
        switch reply.error ?? "" {
        case "community_config_invalid":error=appText("discovery.local_index_configuration_inva_59e68cbcb")
        case "community_source_invalid_or_duplicate":error=appText("discovery.source_address_name_invalid_00eedf4c9")
        case "community_download_or_format_failed":error=body["op"] as? String == "catalog.community.import" ? appText("discovery.index_format_invalid_56b3aa109") : appText("discovery.synchronization_failed_network_39c72338b")
        case "cancelled":error=appText("discovery.synchronization_cancelled_cbed21758")
        default:error=appText("discovery.index_operation_incomplete_b1ea00a23", "\(reply.error ?? appText("discovery.unknown_error_13a46616e"))")
        }
      }
    }
  }
}
