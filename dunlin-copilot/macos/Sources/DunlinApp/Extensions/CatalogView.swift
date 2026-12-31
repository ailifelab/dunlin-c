import AppKit
import SwiftUI
import CDesktop

struct CatalogConfiguration:Decodable {let path:String}
struct CatalogVersion:Decodable,Identifiable {
  var id:String{version}
  let version:String;let digest:String;let installable:Bool;let installed:Bool;let reason:String
  let manifestDigest:String?
  let engines:ExtensionEngines?
  let platforms:[String]?
  let capabilities:[String]?

  private enum CodingKeys:String,CodingKey {case version,digest,manifestDigest,installable,installed,reason,engines,platforms,capabilities}
  init(from decoder:Decoder)throws {
    let c=try decoder.container(keyedBy:CodingKeys.self)
    version=try c.decode(String.self,forKey:.version)
    digest=try c.decode(String.self,forKey:.digest)
    manifestDigest=try c.decodeIfPresent(String.self,forKey:.manifestDigest)
    installable=try c.decode(Bool.self,forKey:.installable)
    installed=try c.decode(Bool.self,forKey:.installed)
    reason=try c.decode(String.self,forKey:.reason)
    engines=try? c.decode(ExtensionEngines.self,forKey:.engines)
    platforms=try? c.decode([String].self,forKey:.platforms)
    capabilities=try? c.decode([String].self,forKey:.capabilities)
  }
  var reviewableAssetDigest:String? { installed && reason != "version_withdrawn" ? manifestDigest : nil }
}
private struct CatalogAssetReview:Identifiable { let id:String }
struct CatalogEntry:Decodable,Identifiable {
  var id:String{packageId}
  let packageId:String;let kind:String;let displayName:String;let description:String?;let publisher:String;let license:String;let versions:[CatalogVersion]

  private enum CodingKeys: String, CodingKey { case packageId, kind, displayName, description, publisher, license, versions }
  init(from decoder: Decoder) throws {
    let fields = try decoder.container(keyedBy: CodingKeys.self)
    packageId = try fields.decode(String.self, forKey: .packageId)
    kind = try fields.decode(String.self, forKey: .kind)
    displayName = try fields.decode(String.self, forKey: .displayName)
    description = try? fields.decode(String.self, forKey: .description)
    publisher = try fields.decode(String.self, forKey: .publisher)
    license = try fields.decode(String.self, forKey: .license)
    versions = try fields.decode([CatalogVersion].self, forKey: .versions)
  }
}
struct CatalogSource:Decodable,Identifiable {
  let id:String;let url:String;let title:String;let publicKey:String;let catalogID:String;let revision:Int64;let verifiedAt:Int64;let expiresAt:Int64;let error:String;let enabled:Bool;let entries:[CatalogEntry]
}
struct CatalogDependencyReview: Decodable, Identifiable {
  struct Item: Decodable, Identifiable {
    var id: String { package }
    let package: String
    let displayName: String
    let version: String
    let digest: String
    let manifestDigest: String
  }
  var id: String { planDigest }
  let source: String
  let package: String
  let version: String
  let revision: Int64
  let keyID: String
  let planDigest: String
  let items: [Item]
  let installed: [String]
}
struct CatalogDependencyProblem: Decodable {
  let package: String?
  let version: String?
}
struct CatalogPlanInstallation: Decodable {
  let installed: [String]?
  let reused: [String]?
  let package: String?
}
enum CatalogDependencyResult: Decodable {
  case review(CatalogDependencyReview)
  case problem(CatalogDependencyProblem)

  init(from decoder: Decoder) throws {
    if let review = try? CatalogDependencyReview(from: decoder) { self = .review(review) }
    else { self = .problem(try CatalogDependencyProblem(from: decoder)) }
  }
}
private struct CatalogReply<T: Decodable>: Decodable {
  let ok: Bool
  let typedReply: WorkspaceReply<T>?

  private enum CodingKeys: String, CodingKey { case ok }
  init(from decoder: Decoder) throws {
    let fields = try decoder.container(keyedBy: CodingKeys.self)
    ok = try fields.decode(Bool.self, forKey: .ok)
    typedReply = try? WorkspaceReply<T>(from: decoder)
  }
}
extension WorkspaceStore {
  func catalogRequest<T:Decodable>(_ body:[String:Any],as:T.Type,cancel:Callbacks?=nil,completion:@escaping(WorkspaceReply<T>)->Void) {
    guard let handle,let data=try? JSONSerialization.data(withJSONObject:body),let raw=String(data:data,encoding:.utf8) else{return}
    let operation=body["op"] as? String
    let epoch=identityEpoch
    queue.async {
      let box=cancel ?? Callbacks()
      var hooks=dc_hooks(user:Unmanaged.passUnretained(box).toOpaque(),event:nil,approve:nil,cancelled:{ctx in
        guard let ctx else{return 1};return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1:0
      })
      let reply = self.decode(dc_catalog_call(handle.raw,raw,&hooks), as: CatalogReply<T>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        // The C transaction can commit before the native catalog rows are decoded.
        if reply?.ok == true && (operation == "catalog.refresh" || operation == "catalog.verify") {
          self.refreshThemes()
        }
        completion(reply?.typedReply ?? WorkspaceReply(ok:false,error:appText("catalog.shop_service_did_return_e55ba4201"),data:nil))
      }
    }
  }
}
// 第三方包名可能与内置页面同名。用页面类型选择副标题，包名始终按原文显示。
enum CatalogHeading: Equatable {
  case store, plugins, sources, themes, assets, detail(String)

  var title: String {
    switch self {
    case .store: appText("catalog.shop_61f96c6aa")
    case .plugins: appText("catalog.plugin_store_d4296f50f")
    case .sources: appText("catalog.source_shop_7d12a6e6b")
    case .themes: appText("catalog.skin_fc0d7cf23")
    case .assets: appText("catalog.compatible_assets_ff097a44d")
    case .detail(let name): name
    }
  }
}

struct CatalogView:View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  private let closeMarketplace:(()->Void)?
  @State private var compatibility:CompatibilityStatus?
  var scope="global";var scopeID=""
  @State private var sources:[CatalogSource]=[]
  @State private var configurationPath=""
  @State private var renaming:CatalogSource?
  @State private var renamedTitle=""
  @State private var kind="skill"
  init(scope:String="global",scopeID:String="",initialKind:String="skill",initialQuery:String="",closeMarketplace:(()->Void)?=nil,onTitleChange:((CatalogHeading?)->Void)?=nil){self.onTitleChange=onTitleChange;self.scope=scope;self.scopeID=scopeID;self.closeMarketplace=closeMarketplace;_kind=State(initialValue:initialKind);_query=State(initialValue:initialQuery)}
  @State private var query=""
  @State private var title="";@State private var url="";@State private var key=""
  @State private var adding=false;@State private var error="";@State private var status=""
  @State private var busy=false;@State private var cancel:Callbacks?
  @State private var managingSources=false
  @State private var detail:CatalogSelection?
  @State private var assetReview:CatalogAssetReview?
  var onTitleChange:((CatalogHeading?) -> Void)?
  private var environmentTitle:String {
    guard let compatibility else{return appText("catalog.checking_compatibility_environ_093056332")}
    if compatibility.healthy{return appText("catalog.dsh_compatible_environment_rea_f41cb98be")}
    if compatibility.state=="outdated"{return appText("catalog.dsh_imperative_environment_ver_ed364a065")}
    return compatibility.state=="off" ? appText("catalog.dsh_compatibility_yet_open_fc4a0a7cf"):appText("catalog.dsh_compatible_environment_843b2aa90")
  }
  var body:some View {
    VStack(alignment:.leading,spacing:20) {
      if let detail, let source=sources.first(where:{$0.id==detail.source}),
         let entry=source.entries.first(where:{$0.id==detail.package}) {
        CatalogPackageDetail(source:source,entry:entry,initialVersion:detail.version,scope:scope,scopeID:scopeID,
          busy:busy,showTitle:onTitleChange == nil,back:{self.detail=nil},reload:reload,reviewAsset:reviewAsset,
          install:{version,offline,destination in install(source,entry,version,offline:offline,destination:destination)})
      } else {
      if managingSources {
        HStack {
          Button(appText("catalog.back_mall_528bc4574")){managingSources=false}.accessibilityIdentifier("catalog.back")
          if onTitleChange == nil {Text(appText("catalog.source_shop_7d12a6e6b")).font(.title2.weight(.semibold))}
          Spacer()
          Button(appText("catalog.add_source_db8adbfb5")){adding=true}.accessibilityIdentifier("catalog.add")
        }
      } else {
      HStack {
        Picker(appText("catalog.contents_7a6883064"),selection:$kind){Text(appText("catalog.skills_shop_222491d06")).tag("skill");Text(appText("catalog.plugin_store_d4296f50f")).tag("plugin");Text(appText("catalog.theme_788db1cfe")).tag("theme");Text(appText("catalog.compatible_assets_ff097a44d")).tag("engine-assets")}.pickerStyle(.segmented).frame(maxWidth:500)
        Spacer();Button(appText("catalog.management_sources_a0b36fdd6")){managingSources=true}.accessibilityIdentifier("catalog.sources")
      }
      TextField(appText("catalog.search_name_description_1359b3434"), text: $query).textFieldStyle(.roundedBorder)
        .accessibilityIdentifier("catalog.search")
      if kind == "plugin" {
        HStack(spacing:20) {
          VStack(alignment:.leading,spacing:6) {
            Label(environmentTitle,systemImage:"puzzlepiece.extension").font(.headline)
            Text(compatibility?.healthy == true ? appText("catalog.supported_plugins_installed_b624f6923") : compatibility?.state == "outdated" ? appText("catalog.view_compatibility_1f9fb37ae") : appText("catalog.python_plugin_checks_7696a53a5")).font(.caption).foregroundStyle(.secondary)
          }
          Spacer()
          Button(compatibility?.healthy == true ? appText("catalog.view_compatible_environment_aca7e1fef") : appText("catalog.check_environment_a7d685405")) {
            closeMarketplace?()
            store.showSettings("DSH 兼容环境", using: openSettings)
          }.accessibilityIdentifier("catalog.environment")
        }.padding(18).background((compatibility?.state=="outdated" ? Color.orange : store.themeTint).opacity(0.09),in:RoundedRectangle(cornerRadius:12))
      }

      }
      if managingSources {
      GroupBox(appText("catalog.source_local_stores_fa0f2cc73")) {
        VStack(alignment:.leading,spacing:10) {
          Text(appText("catalog.self_adds_trusted_directory_us_2b996b8e2")).font(.callout).foregroundStyle(.secondary)
          HStack {
            Text("catalog-sources.json").font(.system(.caption,design:.monospaced))
            Spacer()
            Button(appText("catalog.show_finder_1280364b7")) {NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath:configurationPath)])}.disabled(configurationPath.isEmpty)
            Button(appText("catalog.reread_configuration_5d3bf702b"),action:reload).disabled(busy)
          }
        }.frame(maxWidth:.infinity,alignment:.leading).padding(10)
      }
      }
      if managingSources {
      ForEach(sources){source in
        GroupBox {
          VStack(alignment:.leading,spacing:16){
            HStack {
              VStack(alignment:.leading,spacing:5){Text(source.title).font(.headline);Text(source.url).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)}
              Spacer()
              Button(appText("catalog.rename_ec4cd05f5")) {renamedTitle=source.title;renaming=source}
              if source.enabled {
                Button(appText("common.refresh")){refresh(source)};Button(appText("catalog.import_directory_dc3728fef")){importCatalog(source)};Button(appText("catalog.disable_source_620153275")){changeSource(source,false)}
              } else {Button(appText("catalog.recovery_source_fd589aea1")){changeSource(source,true)}}
            }
            HStack {
              Text(source.revision<0 ? appText("catalog.directory_yet_downloaded_0f7038d61"):appText("catalog.approved_amended_83f73c403", "\(source.revision)"))
              if source.expiresAt>0 {Text(appText("catalog.valid_until_f064aca68", "\(Date(timeIntervalSince1970:Double(source.expiresAt)).formatted(date:.abbreviated,time:.shortened))"))}
            }.font(.caption).foregroundStyle(.secondary)
            if !source.error.isEmpty {Label(reason(source.error),systemImage:"exclamationmark.triangle").font(.caption).foregroundStyle(.orange)}
          }.padding(12)
        }
      }
      } else {
        let packages = sources.filter(\.enabled).flatMap { source in
          source.entries.compactMap { entry in
            entry.kind == kind && (query.isEmpty || [entry.packageId, entry.displayName, entry.description ?? "", entry.publisher].contains { $0.localizedCaseInsensitiveContains(query) })
              ? CatalogListing(source:source, entry:entry) : nil
          }
        }
        LazyVGrid(columns:kind == "plugin" ? [GridItem(.flexible())] : [GridItem(.flexible(),spacing:16),GridItem(.flexible())],alignment:.leading,spacing:16) {
          ForEach(packages) { item in
            CatalogPackageRow(entry:item.entry,sourceTitle:item.source.title,busy:busy,reviewAsset:reviewAsset,
              showDetail:{version in detail=CatalogSelection(source:item.source.id,package:item.entry.id,version:version)},
              install:{version,offline in install(item.source,item.entry,version,offline:offline,destination:nil)})
          }
        }
        if packages.isEmpty && !sources.isEmpty && kind != "plugin" {
          ContentUnavailableView(query.isEmpty ? appText("catalog.such_content_available_dd3fdfbc2") : appText("catalog.relevant_entry_found_8876ddf9c"),systemImage:"magnifyingglass")
        }
      }
      if sources.isEmpty && (kind != "plugin" || managingSources) {ContentUnavailableView(appText("catalog.source_added_88ef597a7"),systemImage:"storefront",description:Text(appText("catalog.adds_directory_using_source_55a2a0495")))}
      if !managingSources && kind == "plugin" {
        DiscoveryView(canInstall: compatibility?.healthy == true, query: query)
      }
      }
      if busy {HStack {ProgressView().controlSize(.small);Text(appText("catalog.downloading_authenticating_97ab6e988"));Spacer();Button(appText("common.cancel")){cancel?.cancel()}}}
      if !status.isEmpty {Text(status).font(.callout).foregroundStyle(.secondary)}
      if !error.isEmpty {Text(error).foregroundStyle(.red).textSelection(.enabled)}
    }.onAppear(perform:reload)
      .onChange(of:pageTitle,initial:true){_,title in onTitleChange?(title)}
      .onChange(of:store.identityEpoch){_,_ in detail=nil;assetReview=nil;managingSources=false;sources=[];configurationPath="";renaming=nil;compatibility=nil;error="";status="";busy=false;cancel?.cancel();reload()}
      .onChange(of:kind){_,_ in query = ""; reload()}
      .onChange(of:store.pluginFaultNotice){_,_ in reload()}
      .onDisappear {cancel?.cancel();onTitleChange?(nil)}
      .sheet(item:$assetReview) { selection in
        VStack(alignment:.leading) {
          HStack {Text(appText("settings.dsh")).font(.title2);Spacer();Button(appText("common.done")){assetReview=nil}}
          ScrollView {CompatibilityView(catalogAssetDigest:selection.id)}
        }.padding(24).frame(width:720,height:570)
      }
      .sheet(item:$renaming){source in
        VStack(alignment:.leading,spacing:18) {
          Text(appText("catalog.rename_source_8067b6e8d")).font(.title2.weight(.semibold))
          TextField(appText("catalog.source_name_f5a07dbcf"),text:$renamedTitle)
          Text(appText("catalog.directory_address_public_b8646e616")).font(.caption).foregroundStyle(.secondary)
          HStack {Spacer();Button(appText("common.cancel")){renaming=nil};Button(appText("common.save")) {
            store.catalogRequest(["op":"catalog.rename","id":source.id,"title":renamedTitle],as:[CatalogSource].self){r in if r.ok {sources=r.data ?? [];renaming=nil;error=""}else{error=reason(r.error ?? "")}}
          }.disabled(renamedTitle.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)}
        }.padding(24).frame(width:500)
      }
      .sheet(isPresented:$adding){
        VStack(alignment:.leading,spacing:20){
          Text(appText("catalog.add_shop_source_104e725ca")).font(.title2.weight(.semibold))
          Form {TextField(appText("chat_schedule.name_d44e9b3d3"),text:$title);TextField(appText("catalog.https_directory_address_088dce50f"),text:$url);TextField(appText("catalog.ed_public_key_bit_hexadecimal_e000569e4"),text:$key)}
          Text(appText("catalog.check_public_key_cfd6c333b")).font(.callout).foregroundStyle(.secondary)
          HStack {Spacer();Button(appText("common.cancel")){adding=false};Button(appText("catalog.trust_add_35cdc7f9a")){add()}.buttonStyle(.borderedProminent).disabled(title.isEmpty||url.isEmpty||key.count != 64)}
        }.padding(28).frame(width:650)
      }
  }
  private var pageTitle: CatalogHeading {
    if let detail,let source=sources.first(where:{$0.id==detail.source}),
       let entry=source.entries.first(where:{$0.id==detail.package}) {return .detail(entry.displayName)}
    if managingSources {return .sources}
    return kind=="plugin" ? .plugins : kind=="theme" ? .themes : kind=="engine-assets" ? .assets : .store
  }
  private func reload(){store.catalogRequest(["op":"catalog.config"],as:CatalogConfiguration.self){r in configurationPath=r.data?.path ?? ""};store.extensionRequest(["op":"compat.status"],as:CompatibilityStatus.self){r in compatibility=r.data};store.catalogRequest(["op":"catalog.list"],as:[CatalogSource].self){r in if r.ok {sources=r.data ?? [];error=""} else {sources=[];error=reason(r.error ?? "")}}}
  private func add(){store.catalogRequest(["op":"catalog.add","id":UUID().uuidString,"title":title,"url":url,"publicKey":key.lowercased()],as:[CatalogSource].self){r in if r.ok {sources=r.data ?? [];adding=false;title="";url="";key="";error=""}else{error=reason(r.error ?? "")}}}
  private func refresh(_ source:CatalogSource){
    busy=true;error="";status="";let box=Callbacks();cancel=box
    store.catalogRequest(["op":"catalog.refresh","id":source.id],as:[CatalogSource].self,cancel:box){r in
      busy=false;cancel=nil
      if r.ok {sources=r.data ?? [];status=appText("catalog.directory_validated_78fe63bec")}
      else {
        error=reason(r.error ?? "")
        store.catalogRequest(["op":"catalog.list"],as:[CatalogSource].self) { cached in
          if cached.ok, let rows=cached.data {sources=rows}
        }
      }
    }
  }
  private func changeSource(_ source:CatalogSource,_ enabled:Bool){store.catalogRequest(["op":enabled ? "catalog.restore":"catalog.remove","id":source.id],as:[CatalogSource].self){r in if r.ok {sources=r.data ?? []}else{error=reason(r.error ?? "")}}}
  private func readJSON(max:Int)->String? {
    let panel=NSOpenPanel();panel.canChooseDirectories=false;panel.canChooseFiles=true;panel.allowsMultipleSelection=false
    guard panel.runModal() == .OK,let url=panel.url else{return nil}
    do {let size=(try url.resourceValues(forKeys:[.fileSizeKey])).fileSize ?? Int.max;guard size<=max else{error=appText("catalog.file_excess_allowed_3ca062d6b");return nil};return try String(contentsOf:url,encoding:.utf8)}catch{self.error=error.localizedDescription;return nil}
  }
  private func importCatalog(_ source:CatalogSource){guard let raw=readJSON(max:4194304) else{return};store.catalogRequest(["op":"catalog.verify","id":source.id,"envelope":raw],as:[CatalogSource].self){r in if r.ok {sources=r.data ?? [];error=""}else{error=reason(r.error ?? "")}}}
  private func reviewAsset(_ digest:String){assetReview=CatalogAssetReview(id:digest)}
  private func install(_ source:CatalogSource,_ entry:CatalogEntry,_ version:CatalogVersion,offline:Bool,destination:CatalogDestination?){
    var request:[String:Any]=["op":"catalog.install","source":source.id,"package":entry.packageId,"version":version.version]
    if offline {guard let raw=readJSON(max:12582912) else{return};request["archive"]=raw}
    busy=true;error="";let box=Callbacks();cancel=box
    store.catalogRequest(request,as:NoData.self,cancel:box){r in busy=false;cancel=nil;if r.ok {
      status=entry.kind=="engine-assets" ? appText("catalog.downloaded_validated_approval_3ec926512", "\(entry.displayName)", "\(version.version)") :
        appText("catalog.installed_contents_stored_loca_0f34d9d08", "\(entry.displayName)", "\(version.version)")
      if let destination,entry.kind=="skill" {store.workspaceRequest(["op":"skills.bind","scope":destination.scope,"scopeID":destination.id,"source":"catalog:"+source.id,"package":entry.packageId,"version":version.version,"mode":"enable"],as:NoData.self){r in if !r.ok{error=reason(r.error ?? "")}else{status=appText("catalog.installed_enabled_535211f83")+entry.displayName+" · "+destination.name}}}
      reload()
    }else{error=reason(r.error ?? "")}}
  }
  private func reason(_ code:String)->String {catalogReason(code)}
}
func catalogReason(_ code:String)->String {
  switch code {
  case "source_config_invalid":return appText("catalog.source_profile_format_invalid_2c070eb67")
  case "source_config_unreadable":return appText("catalog.source_profile_readable_8b21a5c6c")
  case "source_identity_changed":return appText("catalog.address_public_key_e4adf8721")
  case "engine_asset_download_failed":return appText("catalog.compatible_asset_download_fail_7e601a155")
  case "engine_asset_digest_mismatch","invalid_engine_asset_archive","engine_asset_integrity_failed":return appText("catalog.compatible_assets_were_validat_3ca0ef7fe")
  case "catalog_changed_during_asset_download":return appText("catalog.directory_changed_while_downlo_1cda12f53")
  case "compatibility_asset_provider_unsupported":return appText("catalog.client_does_fafee7948")
  case "source_config_conflict":return appText("catalog.there_conflict_over_source_e6db161b6")
  case "source_config_write_failed":return appText("catalog.source_configuration_failed_wr_d7087057e")
  case "source_config_commit_pending","source_config_durability_unknown":return appText("catalog.profile_writing_results_need_8856a071b")
  case "dsh_environment_not_ready":return appText("catalog.dsh_compatible_environments_0b091f1ae")
  case "dsh_version_unsupported":return appText("catalog.dsh_version_requested_6ef92722c")
  case "python_environment_not_ready":return appText("catalog.configure_verify_a4e2b9f48")
  case "extension_service_unsupported":return appText("catalog.service_interface_required_2eaf6f34c")
  case "extension_host_unsupported":return appText("catalog.operating_environment_required_5e3a08a44")
  case "extension_host_not_ready":return appText("catalog.need_compatible_environment_cu_a3c7f0f9f")
  case "theme_host_not_ready":return appText("catalog.host_needed_684ccbd5a")
  case "source_disabled":return appText("catalog.source_disabled_54501b16b")
  case "version_withdrawn":return appText("catalog.publisher_withdrawn_ed5768cd4")
  case "cached_catalog_expired":return appText("catalog.verified_cache_directory_aefca15bf")
  case "catalog_expired","catalog_missing_or_expired","invalid_or_expired_catalog":return appText("catalog.directory_invalid_44a0d2d99")
  case "invalid_signature_or_envelope":return appText("catalog.catalog_signature_verification_failed_c_0e936324b")
  case "catalog_revision_rollback_or_conflict","immutable_catalog_version_changed":return appText("catalog.source_version_retreated_9a3fcaa00")
  case "catalog_page_mismatch","catalog_cursor_cycle","invalid_catalog_cursor_url":
    return appText("catalog.directory_breakout_information_21b0c8ef4")
  case "catalog_page_limit":return appText("catalog.table_contents_exceeded_de5a2cb0f")
  case "catalog_source_changed":return appText("catalog.source_directory_ee10e9c64")
  case "package_digest_mismatch","manifest_contract_mismatch":return appText("catalog.contents_package_0e4c71a7b")
  case "unsafe_or_incomplete_archive":return appText("catalog.unsafe_path_excess_file_bf858d844")
  case "platform_or_architecture_unsupported":return appText("catalog.system_processor_1a8a1cdb2")
  case "dependencies_not_resolved":return appText("catalog.reliance_satisfied_114c5744b")
  case "catalog_dependency_cycle":return appText("catalog.reliance_formation_cycles_4e906e61d")
  case "catalog_dependency_version_conflict":return appText("catalog.same_package_requires_differen_29a5784bc")
  case "catalog_dependency_limit":return appText("catalog.need_rely_more_f7c9e478a")
  case "invalid_catalog_dependency":return appText("catalog.existence_invalid_cross_7cab58950")
  case "version_missing":return appText("catalog.there_required_version_b28beaebe")
  case "catalog_plan_changed","catalog_install_state_changed","invalid_catalog_plan_digest":
    return appText("catalog.directory_local_version_20b25ca96")
  case "catalog_dependency_unavailable":return appText("catalog.accurate_versions_missing_20de5d656")
  case "catalog_install_state_unknown":return appText("catalog.install_results_checked_db67617ab")
  case "unknown_dunlin_abi":return appText("catalog.undeclared_dunlin_interface_ve_16581ac02")
  case "catalog_download_failed":return appText("catalog.directory_download_7efb88374")
  case "package_download_failed":return appText("catalog.download_completed_version_ins_bdb05c340")
  case "cancelled":return appText("agent_collaboration.canceled_a37778f17")
  default:return code
  }
}
private struct CatalogDestination:Hashable {
  let scope:String
  let id:String
  let name:String
}
private struct CatalogSelection:Equatable {
  let source:String
  let package:String
  let version:String
}
private struct CatalogListing:Identifiable {
  struct ID:Hashable {let source:String;let package:String}
  let source:CatalogSource
  let entry:CatalogEntry
  var id:ID { ID(source:source.id,package:entry.packageId) }
}
private struct CatalogPackageRow:View {
  @EnvironmentObject var store:WorkspaceStore
  let entry:CatalogEntry
  let sourceTitle:String
  let busy:Bool
  let reviewAsset:(String)->Void
  let showDetail:(String)->Void
  let install:(CatalogVersion,Bool)->Void
  @State private var version=""
  var selected:CatalogVersion? {entry.versions.first(where:{$0.version==version}) ?? entry.versions.first}
  var body:some View {
    VStack(alignment:.leading,spacing:12) {
      HStack(alignment:.top,spacing:14) {
        Image(systemName:entry.kind == "skill" ? "square.stack.3d.up" : entry.kind == "theme" ? "paintpalette" : "puzzlepiece.extension")
          .font(.title2).foregroundStyle(store.themeTint).frame(width:44,height:44)
          .background(store.themeTint.opacity(0.09),in:RoundedRectangle(cornerRadius:11))
        VStack(alignment:.leading,spacing:5) {
          Text(entry.displayName).font(.headline)
          if let summary=entry.description,!summary.isEmpty {Text(summary).font(.callout).foregroundStyle(.secondary)}
          Text(sourceTitle+" · "+entry.publisher).font(.caption).foregroundStyle(.secondary)
        }
      }
      if let selected {
        if !selected.reason.isEmpty {
          Label(catalogReason(selected.reason),systemImage:"exclamationmark.circle").font(.callout).foregroundStyle(.secondary)
        } else if entry.kind != "skill" && entry.kind != "engine-assets" {
          Label(appText("catalog.unverified_versions_should_car_ab37f90ed"),systemImage:"info.circle").font(.caption).foregroundStyle(.secondary)
        }
        HStack {
          if entry.versions.count>1 {
            Picker(appText("catalog.version_5f76b2bf8"),selection:Binding(get:{self.selected?.version ?? ""},set:{version=$0})) {
              ForEach(entry.versions){Text($0.version).tag($0.version)}
            }.labelsHidden().fixedSize()
          } else {Text(selected.version).font(.caption.monospacedDigit()).foregroundStyle(.secondary)}
          Spacer()
          if entry.kind == "skill" && selected.installed {
            Label(appText("catalog.already_local_library_e250e88b4"), systemImage: "checkmark.circle").font(.caption).foregroundStyle(.secondary)
          }
          Button(entry.kind == "skill" && !selected.installed ? appText("catalog.view_install_6a65264fa") : appText("catalog.details_2872b73ac")) {
            showDetail(selected.version)
          }.accessibilityIdentifier("catalog.detail." + entry.packageId)
          if entry.kind == "engine-assets" {
            assetAction(selected,busy:busy,review:reviewAsset,download:{install(selected,false)})
          } else if entry.kind != "skill" {
            Menu(selected.installed ? appText("catalog.installed_a8b6c39dc"):appText("catalog.install_e8f88f51c")) {Button(appText("catalog.download_install_ac69f68b7")){install(selected,false)};Button(appText("catalog.install_file_validation_1941f6262")){install(selected,true)}}.disabled(busy || !selected.installable)
          }
        }
      }
    }.padding(20).frame(maxWidth:.infinity,minHeight:entry.kind=="plugin" ? 95:140,alignment:.topLeading)
      .background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))
  }
}

@ViewBuilder private func assetAction(_ version:CatalogVersion,busy:Bool,review:@escaping(String)->Void,download:@escaping()->Void) -> some View {
  if let digest=version.reviewableAssetDigest {
    Button(appText("catalog.verify_switch_da8f208a7")){review(digest)}.disabled(busy).accessibilityIdentifier("catalog.engine.review")
  } else {
    Button(appText("catalog.download_verify_9ffe17fac"),action:download).disabled(busy || !version.installable).accessibilityIdentifier("catalog.engine.download")
  }
}

private struct CatalogPackageDetail:View {
  @EnvironmentObject var store:WorkspaceStore
  let source:CatalogSource
  let entry:CatalogEntry
  let initialVersion:String
  let scope:String
  let scopeID:String
  let busy:Bool
  let showTitle:Bool
  let back:()->Void
  let reload:()->Void
  let reviewAsset:(String)->Void
  let install:(CatalogVersion,Bool,CatalogDestination?)->Void
  @State private var version=""
  @State private var destination:CatalogDestination?
  @State private var dependencyReview: CatalogDependencyReview?
  @State private var dependencyReviewLoading = false
  @State private var dependencyReviewError = ""
  private var destinations:[CatalogDestination] {
    var choices=[CatalogDestination(scope:"global",id:"",name:appText("catalog.global_enabled_301f47327"))]
    choices += store.projects.map{CatalogDestination(scope:"project",id:$0.id,name:appText("catalog.item_3502bf77e")+$0.name)}
    if let chat=store.selectedChat {choices.append(CatalogDestination(scope:"chat",id:chat.id,name:appText("catalog.chat_96dabf24d")+chat.title))}
    return choices
  }
  private var selected:CatalogVersion? {entry.versions.first{$0.version==(version.isEmpty ? initialVersion:version)}}
  var body:some View {
    VStack(alignment:.leading,spacing:28) {
      if showTitle {Text(entry.displayName).font(.title.weight(.semibold));Divider()}
      if let selected {
        if entry.kind=="skill" {
          VStack(alignment:.leading,spacing:10) {
            Text(entry.description ?? entry.displayName).font(.headline)
            Text(source.title+" · "+entry.publisher+" · "+entry.license).foregroundStyle(.secondary)
          }.frame(maxWidth:.infinity,alignment:.leading).padding(22).background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))
          HStack(spacing:24) {
            VStack(alignment:.leading) {
              Text(appText("catalog.installed_cf919c105")).font(.callout)
              Picker(appText("catalog.installed_cf919c105"),selection:$destination){
                Text(appText("catalog.download_local_library_only_d1e2b224f")).tag(nil as CatalogDestination?)
                ForEach(destinations,id:\.self){Text($0.name).tag(Optional($0))}
              }.labelsHidden()
            }
            VStack(alignment:.leading) {
              Text(appText("catalog.version_5f76b2bf8")).font(.callout)
              Picker(appText("catalog.version_5f76b2bf8"),selection:Binding(get:{selected.version},set:{version=$0})){
                ForEach(entry.versions){Text($0.version).tag($0.version)}
              }.labelsHidden()
            }
          }
          VStack(alignment:.leading,spacing:12) {
            Text(appText("catalog.use_requirements_450b2b1b9")).font(.headline)
            if let platforms=selected.platforms {Text(appText("catalog.application_platform_779e2829a")+platforms.joined(separator:" / "))}
            if let capabilities=selected.capabilities,!capabilities.isEmpty {Text(appText("catalog.capacity_make_declaration_f67f5af30")+capabilities.joined(separator: appText("common.list_separator")))}
            Text(appText("catalog.authorization_files_orders_97dd32dd2"))
            Text(selected.installable ? appText("catalog.source_signatures_bag_summarie_30c59b05a") : catalogReason(selected.reason))
            Text("SHA-256 · "+selected.digest).font(.caption.monospaced()).textSelection(.enabled)
          }.font(.callout).frame(maxWidth:.infinity,alignment:.leading).padding(22).background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))
        } else {
          let gate=selected.reason
          let blocked = ["dsh_version_unsupported","extension_service_unsupported","extension_host_unsupported","platform_or_architecture_unsupported","unknown_dunlin_abi"].contains(gate)
          VStack(alignment:.leading,spacing:10) {
            Text(blocked ? appText("catalog.incompatibility_eeb30270c") : (selected.installable || gate == "dsh_environment_not_ready") ? appText("catalog.supported_fit_slots_51085091d") : appText("catalog.installation_conditions_yet_me_d05cd41ac")).font(.headline)
            Text(entry.description ?? entry.displayName)
          }.padding(20).frame(maxWidth:.infinity,alignment:.leading)
            .background((blocked ? Color.orange:store.themeTint).opacity(0.10),in:RoundedRectangle(cornerRadius:12))
          VStack(spacing:0){
            detailRow(entry.kind=="engine-assets" ? appText("catalog.compatible_engine_862166935") : appText("catalog.plugin_type_93603925b"),selected.engines?.host=="node-dsh" ? "DSH / TypeScript":selected.engines?.host ?? appText("catalog.stated_524a0bd8b"))
            Divider()
            detailRow(appText("catalog.compatible_baselines_c5694d560"),selected.engines?.dsh ?? selected.engines?.dunlin ?? appText("catalog.stated_524a0bd8b"))
            Divider()
            detailRow(appText("catalog.competency_check_5a474bc40"),selected.installable ? appText("catalog.match_installation_conditions_3e995c921"):catalogReason(gate))
          }.padding(.horizontal,20).background(store.themeSurface)
          VStack(alignment:.leading,spacing:12) {
            Text(source.title+" · "+entry.publisher+" · "+entry.license)
            Text(entry.kind=="engine-assets" ? appText("catalog.after_downloading_validation_7d58cd280") : appText("catalog.installed_mall_b3511fde4"))
            Text("SHA-256 · "+selected.digest).font(.caption.monospaced()).textSelection(.enabled)
          }.foregroundStyle(.secondary)
        }
        Spacer(minLength:20)
        HStack {
          Button(appText("catalog.back_mall_528bc4574"), action: back).accessibilityIdentifier("catalog.detail.back")
          Spacer()
          if selected.reason == "dependencies_not_resolved" {
            Button(appText("catalog.view_dependency_scheme_dcf095180")) { loadDependencyReview(selected.version) }
              .disabled(busy || dependencyReviewLoading)
              .accessibilityIdentifier("catalog.review-dependencies")
          }
          if entry.kind=="skill" {
            Button(appText("catalog.install_file_ba20b64ff")){install(selected,true,destination)}.disabled(busy || !selected.installable)
            Button(selected.installed ? (destination == nil ? appText("catalog.already_local_library_e250e88b4") : appText("catalog.enable_downloaded_version_0fefc4894"))
                                      : (destination == nil ? appText("catalog.download_local_library_425df8926") : appText("catalog.download_enable_74096cb27"))) {
              install(selected,false,destination)
            }.buttonStyle(.borderedProminent)
              .disabled(busy || !selected.installable || (selected.installed && destination == nil))
          } else if entry.kind=="engine-assets" {
            assetAction(selected,busy:busy,review:reviewAsset,download:{install(selected,false,nil)})
          }
        }
        if !dependencyReviewError.isEmpty {
          Text(dependencyReviewError).font(.callout).foregroundStyle(.secondary)
        }
      }
    }.frame(minHeight:460,alignment:.topLeading)
      .onAppear{destination=scope=="global" ? nil : destinations.first{$0.scope==scope && $0.id==scopeID}}
      .onChange(of: version) { _, _ in dependencyReviewError = "" }
      .onChange(of: store.identityEpoch) { _, _ in
        dependencyReview = nil
        dependencyReviewError = ""
        dependencyReviewLoading = false
      }
      .sheet(item: $dependencyReview) { review in
        CatalogDependencyReviewSheet(review: review, onInstalled: reload)
      }
  }
  private func loadDependencyReview(_ requestedVersion: String) {
    dependencyReviewLoading = true
    dependencyReviewError = ""
    let body = ["op":"catalog.planInstall", "source":source.id, "package":entry.id, "version":requestedVersion]
    store.catalogRequest(body, as: CatalogDependencyResult.self) { reply in
      dependencyReviewLoading = false
      guard selected?.version == requestedVersion else { return }
      if reply.ok, case .review(let plan)? = reply.data { dependencyReview = plan; return }
      dependencyReviewError = catalogReason(reply.error ?? appText("catalog.could_read_dependency_scheme_6b4f2e16c"))
      if case .problem(let problem)? = reply.data, let package = problem.package {
        dependencyReviewError += " · " + package + (problem.version.map { " " + $0 } ?? "")
      }
    }
  }
  private func detailRow(_ title:String,_ value:String)->some View {
    HStack{Text(title).fontWeight(.medium);Spacer();Text(value).foregroundStyle(.secondary)}
      .frame(minHeight:58)
  }
}

private struct CatalogDependencyReviewSheet: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let review: CatalogDependencyReview
  let onInstalled: () -> Void
  @State private var request: Callbacks?
  @State private var installed = false
  @State private var status = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("catalog.reliance_programmes_f955faa8f")).font(.title2.weight(.semibold))
      Text(appText("catalog.revision_catalogue_f7a0611ae", "\(review.revision)", "\(review.keyID)")).foregroundStyle(.secondary)
      ScrollView {
        VStack(alignment: .leading, spacing: 12) {
          ForEach(review.items) { item in
            VStack(alignment: .leading, spacing: 5) {
              Text(item.displayName + " · " + item.version).font(.headline)
              if review.installed.contains(item.package) { Text(appText("catalog.already_local_library_e250e88b4")).foregroundStyle(.secondary) }
              Text(appText("catalog.package_sha_eb161ceab") + item.digest).font(.caption.monospaced()).textSelection(.enabled)
              Text(appText("catalog.list_sha_8dc152753") + item.manifestDigest).font(.caption.monospaced()).textSelection(.enabled)
            }.frame(maxWidth: .infinity, alignment: .leading)
          }
        }
      }
      Text(appText("catalog.programme_summary_7a61c6fc2", "\(review.planDigest)")).font(.caption.monospaced()).textSelection(.enabled)
      if !status.isEmpty { Text(status).font(.callout) }
      HStack {
        Spacer()
        if let request {
          ProgressView().controlSize(.small)
          Button(appText("catalog.cancel_download_14d1e349b")) { request.cancel() }
        } else {
          SheetDismissButton(appText("common.close"), dismiss: dismiss)
          if !installed {
            Button(appText("catalog.install_list_version_d7a5098fa"), action: install).buttonStyle(.borderedProminent)
          }
        }
      }
    }.padding(24).frame(width: 590, height: 440)
      .interactiveDismissDisabled(request != nil)
      .onDisappear { request?.cancel() }
  }

  private func install() {
    let callbacks = Callbacks()
    request = callbacks
    status = ""
    let body = ["op":"catalog.installPlan", "source":review.source, "package":review.package,
                "version":review.version, "planDigest":review.planDigest]
    store.catalogRequest(body, as: CatalogPlanInstallation.self, cancel: callbacks) { response in
      request = nil
      if response.ok, let completed = response.data?.installed, let reused = response.data?.reused {
        installed = true
        status = appText("catalog.versions_installed_local_versi_98c2dbf37", "\(completed.count)", "\(reused.count)")
        onInstalled()
      } else {
        status = catalogReason(response.error ?? appText("catalog.installing_failed_a8581cc00"))
        if let package = response.data?.package { status += " · " + package }
      }
    }
  }
}
