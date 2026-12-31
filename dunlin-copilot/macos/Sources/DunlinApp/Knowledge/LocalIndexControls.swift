import CDesktop
import SwiftUI

extension WorkspaceStore {
  func reloadLocalIndex() {
    changeLocalIndex()
  }

  func changeLocalIndex(_ request: [String: Any]? = nil, pause: Bool? = nil) {
    guard !busy, !terminating, !localIndexUpdating, let handle,
          let encoded = try? JSONSerialization.data(withJSONObject: request ?? ["op": "local.settings"]),
          let wire = String(data: encoded, encoding: .utf8) else { return }
    let epoch = identityEpoch
    localIndexUpdating = true
    if request != nil || pause != nil {
      localIndexWorker?.cancel()
      cancelLocalQuery()
    }
    queue.async {
      let change = pause.flatMap {
        self.decode(dc_knowledge_call(handle.raw, $0
          ? "{\"op\":\"knowledge.index.pause\",\"value\":true}"
          : "{\"op\":\"knowledge.index.pause\",\"value\":false}"), as: WorkspaceReply<LocalIndexQueueStatus>.self)
      }
      let settings = self.decode(dc_knowledge_vector_call(handle.raw, wire),
                                 as: WorkspaceReply<LocalIndexSettings>.self)
      let status = self.readLocalIndexQueue(handle)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        self.localIndexUpdating = false
        if let settings, settings.ok, let data = settings.data {
          self.localIndexSettings = data
        }
        self.localIndexQueue = status
        if settings?.ok != true || (pause != nil && change?.ok != true) {
          self.localIndexMessage = settings?.error == "invalid_local_embedding"
            ? appText("local_index_controls.check_model_name_version_4ddd208f1")
            : appText("local_index_controls.local_index_settings_could_bcfe43f99")
        } else if request != nil || pause != nil {
          self.localIndexMessage = ""
          self.localIndexNextTick = .now()
        }
      }
    }
  }

  nonisolated private func readLocalIndexQueue(_ store: NativeStoreReference) -> LocalIndexQueueStatus? {
    decode(dc_knowledge_call(store.raw, "{\"op\":\"knowledge.index.status\"}"),
           as: WorkspaceReply<LocalIndexQueueStatus>.self)?.data
  }

  func saveLocalIndexCredential(_ value: String, completion: @escaping (Bool) -> Void) {
    guard !busy, !terminating, !localIndexUpdating, let key = localIndexSettings?.credentialID(directory: directory),
          value.utf8.count <= 4096, value.utf8.allSatisfy({ (33...126).contains($0) }) else {
      completion(false)
      return
    }
    localIndexUpdating = true
    localIndexWorker?.cancel()
    cancelLocalQuery()
    let epoch = identityEpoch
    DispatchQueue.global(qos: .utility).async {
      let saved = saveCredential(key, value)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        self.localIndexUpdating = false
        self.localIndexMessage = saved ? "" : appText("local_index_controls.couldnt_update_local_service_token_3a56e133e")
        if saved { self.localIndexNextTick = .now() }
        completion(saved)
      }
    }
  }

  func pollLocalIndex() {
    guard !busy, !terminating, pendingIdentitySwitch == nil, !localIndexUpdating,
          localIndexWorker == nil, DispatchTime.now() >= localIndexNextTick,
          let handle, let settings = localIndexSettings, settings.enabled,
          let key = settings.credentialID(directory: directory),
          localIndexQueue?.paused != true else { return }
    let epoch = identityEpoch
    let worker = LocalIndexWorker(store: handle, queue: queue, settings: settings)
    localIndexWorker = worker
    DispatchQueue.global(qos: .utility).async {
      let result: dc_index_tick_result
      let transport: dc_embed_result
      var failure: String?
      let credential: Result<String?, ModelCredentialError> = settings.requiresBearer == false
        ? .success(nil) : readCredential(key, allowInteraction: false)
      switch credential {
      case .success(let bearer):
        (result, transport) = worker.run(bearer: bearer)
      case .failure:
        (result, transport) = (DC_INDEX_EMBED_FAILED, DC_EMBED_AUTH)
        failure = appText("local_index_controls.background_service_couldnt_read_local_e223e27ad")
      }
      let delay: Int
      switch result {
      case DC_INDEX_PUBLISHED, DC_INDEX_REMOVED, DC_INDEX_SEEDED, DC_INDEX_STALE:
        delay = 1
      case DC_INDEX_IDLE, DC_INDEX_PAUSED, DC_INDEX_CANCELLED, DC_INDEX_DISABLED:
        delay = 5
      default:
        delay = 30
      }
      if failure == nil {
        switch result {
        case DC_INDEX_EMBED_FAILED:
          failure = transport == DC_EMBED_AUTH ? appText("local_index_controls.local_embedded_service_refused_939fd998b")
            : appText("local_index_controls.local_embedding_request_failed_636064660")
        case DC_INDEX_QUOTA:
          failure = appText("local_index_controls.vector_index_quotas_1cbc8d67d")
        case DC_INDEX_STORE_FAILED, DC_INDEX_INVALID:
          failure = appText("local_index_controls.local_indexes_available_cc877cc7c")
        default: break
        }
      }
      let message = failure ?? ""
      let status = self.queue.sync { self.readLocalIndexQueue(handle) }
      DispatchQueue.main.async {
        self.localIndexWorker = nil
        guard self.identityEpoch == epoch, !self.localIndexUpdating,
              self.localIndexSettings == settings, result != DC_INDEX_CANCELLED else { return }
        self.localIndexQueue = status
        self.localIndexMessage = message
        self.localIndexNextTick = .now() + .seconds(delay)
      }
    }
  }
}

struct LocalIndexControls: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var wireModel = ""
  @State private var version = ""
  @State private var port = ""
  @State private var dimensions = ""
  @State private var ipv6 = false
  @State private var authenticationChoice: Bool?
  @State private var token = ""

  var body: some View {
    DisclosureGroup(appText("local_index_controls.local_semantic_index_401116cd4")) {
      VStack(alignment: .leading, spacing: 9) {
        Text(appText("local_index_controls.enabled_currently_indexable_c90cd93bf"))
          .font(.callout).foregroundStyle(.secondary)
        if let settings = store.localIndexSettings {
          Text(settings.enabled ? (appText("skills.enabled_b51ef770a") + (settings.wireModel ?? "")) : appText("permission_mode_picker.closed_6744b4c6a"))
            .accessibilityIdentifier("knowledge.localIndex.state")
          if let queue = store.localIndexQueue, settings.enabled {
            Text(queue.paused ? appText("interface.paused") : appText("local_index_controls.pending_ad67661f9", "\(queue.pending)", "\(queue.hasMorePending ? "+" : "")"))
            if queue.scanAfter < queue.scanUntil { Text(appText("local_index_controls.scanning_available_information_03a23b162")) }
          }
          VectorMaintenanceView(enabled: settings.enabled)
          TextField(appText("local_index_controls.model_name_90bd954a5"), text: $wireModel)
          TextField(appText("local_index_controls.model_version_b5a747629"), text: $version)
          HStack {
            TextField(appText("local_index_controls.port_e71ac32b5"), text: $port)
            TextField(appText("local_index_controls.vector_dimensions_895cc19fc"), text: $dimensions)
          }
          Toggle(appText("local_index_controls.use_ipv_loop_219e5b233"), isOn: $ipv6)
          Picker(appText("local_index_controls.certification_services_4457bfebb"), selection: Binding(
            get: { authenticationChoice ?? settings.requiresBearer },
            set: { authenticationChoice = $0 }
          )) {
            if settings.requiresBearer == nil {
              Text(appText("local_index_controls.used_token_e5c6222e3")).tag(nil as Bool?)
            }
            Text(appText("local_index_controls.token_must_used_17ce700ff")).tag(Optional(true))
            Text(appText("local_index_controls.anonymous_do_send_token_e59c6fdb2")).tag(Optional(false))
          }.accessibilityIdentifier("knowledge.localIndex.authentication")
          if (authenticationChoice ?? settings.requiresBearer) == true {
            Text(appText("local_index_controls.content_sent_fbddae1a5"))
              .font(.callout).foregroundStyle(.secondary)
          }
          HStack {
            Button(settings.enabled ? appText("local_index_controls.update_model_settings_4e8c40d73") : appText("local_index_controls.enable_index_3d98697f2"), action: enable)
              .disabled(!valid).accessibilityIdentifier("knowledge.localIndex.enable")
            if settings.enabled {
              Button(appText("local_index_controls.close_index_ddd4f0201")) { store.changeLocalIndex(["op": "local.configure", "enabled": false]) }
                .accessibilityIdentifier("knowledge.localIndex.disable")
              if let queue = store.localIndexQueue {
                Button(queue.paused ? appText("local_index_controls.restore_e0534b8a4") : appText("chat_schedule.pause_8d12fc0d4")) { store.changeLocalIndex(pause: !queue.paused) }
                  .accessibilityIdentifier("knowledge.localIndex.pause")
              }
            }
          }
          if settings.model != nil {
            HStack {
              SecureField(appText("local_index_controls.local_service_token_2255641e5"), text: $token)
              Button(appText("local_index_controls.save_token_6e5f1bf9c")) { store.saveLocalIndexCredential(token) { if $0 { token = "" } } }
                .disabled(token.isEmpty)
              Button(appText("local_index_controls.remove_token_407d0e717")) { store.saveLocalIndexCredential("") { if $0 { token = "" } } }
            }
          }
        } else {
          Button(appText("local_index_controls.reread_settings_30de7fb35")) { store.reloadLocalIndex() }
        }
        if !store.localIndexMessage.isEmpty {
          Text(store.localIndexMessage).font(.callout).foregroundStyle(.secondary)
        }
      }.padding(.vertical, 8).disabled(store.localIndexUpdating || store.busy)
    }
    .onAppear { fill(store.localIndexSettings) }
    .onChange(of: store.localIndexSettings?.epoch) { _, _ in fill(store.localIndexSettings) }
  }

  private var valid: Bool {
    !wireModel.isEmpty && !version.isEmpty &&
      Int(port).map { (1...65535).contains($0) } == true &&
      Int(dimensions).map { (1...4096).contains($0) } == true
  }

  private func enable() {
    guard valid, let port = Int(port), let dimensions = Int(dimensions) else { return }
    var request: [String: Any] = ["op": "local.configure", "enabled": true, "wireModel": wireModel,
                                 "version": version, "port": port, "dimensions": dimensions, "ipv6": ipv6]
    // 缺字段代表旧版的可选令牌模式。显式匿名与强制令牌都须跨表单重存保留。
    if let required = authenticationChoice ?? store.localIndexSettings?.requiresBearer {
      request["requiresBearer"] = required
    }
    store.changeLocalIndex(request)
  }

  private func fill(_ settings: LocalIndexSettings?) {
    wireModel = settings?.wireModel ?? ""
    version = settings?.version ?? ""
    port = settings?.port.map(String.init) ?? ""
    dimensions = settings?.dimensions.map(String.init) ?? ""
    ipv6 = settings?.ipv6 ?? false
    authenticationChoice = nil
    token = ""
  }
}

private struct VectorUsage: Decodable, Sendable {
  let bytes, quota: Int64
  let overQuota: Bool
}

private struct VectorSweep: Decodable {
  let visited, removed: Int
  let after: Int64
}

private enum VectorMaintenance: Identifiable, Sendable {
  case refresh, quota(Int64), sweep, rebuild

  static func bytes(_ text: String) -> Int64? {
    guard text.utf8.allSatisfy({ (48...57).contains($0) }),
          let value = Int64(text), (1...4_294_967_296).contains(value) else { return nil }
    return value
  }

  var id: String {
    switch self {
    case .refresh: return appText("local_index_controls.refresh_usage_77f321964")
    case .quota(let value): return appText("local_index_controls.volume_quota_0d71b671d", "\(value)")
    case .sweep: return appText("local_index_controls.clear_batch_invalid_vectors_f8c42b70d")
    case .rebuild: return appText("local_index_controls.rebuild_knowledge_bank_index_q_9a409379f")
    }
  }

  var detail: String {
    switch self {
    case .refresh: return ""
    case .quota: return appText("local_index_controls.lowering_quota_does_b9ad9920b")
    case .sweep: return appText("local_index_controls.maximum_checked_only_2185555c6")
    case .rebuild: return appText("local_index_controls.rescanning_queuing_information_71cecdf5a")
    }
  }

  func run(_ raw: OpaquePointer) -> (VectorUsage?, LocalIndexQueueStatus?, String) {
    func read<T: Decodable>(_ pointer: UnsafeMutablePointer<CChar>?, _: T.Type) -> T? {
      guard let pointer else { return nil }
      defer { dc_free(pointer) }
      guard let reply = try? JSONDecoder().decode(WorkspaceReply<T>.self,
          from: Data(String(cString: pointer).utf8)), reply.ok else { return nil }
      return reply.data
    }
    func vector<T: Decodable>(_ wire: String, _ type: T.Type) -> T? {
      read(dc_knowledge_vector_call(raw, wire), type)
    }
    var message = appText("local_index_controls.operation_confirmed_refresh_28301570c")
    switch self {
    case .refresh: message = ""
    case .quota(let value):
      if vector("{\"op\":\"quota\",\"bytes\":\(value)}", VectorUsage.self)?.quota == value {
        message = appText("local_index_controls.quota_updated_b827e1d85")
      }
    case .sweep:
      if let batch = vector(#"{"op":"sweep","limit":32}"#, VectorSweep.self) {
        message = appText("local_index_controls.examination_article_clean_up_aa3e119b4", "\(batch.visited)", "\(batch.removed)") +
          (batch.after == 0 ? appText("local_index_controls.round_done_da9b4563b") : appText("local_index_controls.next_batch_621b3aaff"))
      }
    case .rebuild:
      if read(dc_knowledge_call(raw, #"{"op":"knowledge.index.rebuild"}"#), LocalIndexQueueStatus.self) != nil {
        message = appText("local_index_controls.scan_queue_1483d02c7")
      }
    }
    let usage = vector(#"{"op":"usage"}"#, VectorUsage.self)
    let status = read(dc_knowledge_call(raw, #"{"op":"knowledge.index.status"}"#), LocalIndexQueueStatus.self)
    if case .quota(let value) = self, usage?.quota != value { message = appText("local_index_controls.new_quotas_could_b6ff2e2b9") }
    if usage == nil || status == nil { message += appText("local_index_controls.couldnt_read_complete_index_status_d8ce9092d") }
    return (usage, status, message)
  }
}

private struct VectorMaintenanceView: View {
  @EnvironmentObject var store: WorkspaceStore
  let enabled: Bool
  @State private var usage: VectorUsage?
  @State private var input = ""
  @State private var pending: VectorMaintenance?
  @State private var feedback = ""

  var body: some View {
    DisclosureGroup(appText("local_index_controls.vector_space_maintenance_b552f2cce")) {
      VStack(alignment: .leading) {
        if let usage {
          Text(appText("local_index_controls.bytes_used_5977784f1", "\(usage.bytes)", "\(usage.quota)") + (usage.overQuota ? appText("local_index_controls.over_ab0bb431b") : ""))
        }
        HStack {
          TextField(appText("local_index_controls.quota_972db0d28"), text: $input)
            .accessibilityIdentifier("knowledge.localIndex.bytes")
          Button(appText("local_index_controls.apply_quota_178f8bc6b")) {
            if let value = VectorMaintenance.bytes(input) { pending = .quota(value) }
          }.disabled(VectorMaintenance.bytes(input) == nil)
            .accessibilityIdentifier("knowledge.localIndex.quota")
        }
        HStack {
          Button(appText("local_index_controls.refresh_usage_77f321964")) { perform(.refresh) }
          Button(appText("local_index_controls.clean_up_some_02162ef3f")) { pending = .sweep }.disabled(!enabled)
            .accessibilityIdentifier("knowledge.localIndex.sweep")
          Button(appText("local_index_controls.rebuild_queue_8f7bf7ba8")) { pending = .rebuild }.disabled(!enabled)
            .accessibilityIdentifier("knowledge.localIndex.rebuild")
        }
        if !feedback.isEmpty { Text(feedback).font(.callout) }
      }
      .onAppear { perform(.refresh) }
    }
    .alert(item: $pending) { action in
      Alert(title: Text(action.id + "？"), message: Text(action.detail),
            primaryButton: .default(Text(appText("common.confirm"))) { perform(action) }, secondaryButton: .cancel(Text(appText("common.cancel"))))
    }
  }

  private func perform(_ action: VectorMaintenance) {
    guard !store.busy, !store.terminating, !store.localIndexUpdating,
          store.pendingIdentitySwitch == nil, let handle = store.handle else {
      feedback = appText("local_index_controls.time_being_aedd8e7f5")
      return
    }
    let owner = store
    let epoch = owner.identityEpoch
    // 只读刷新不能触发知识库清空搜索结果。
    let editing: Bool
    switch action {
    case .refresh: editing = false
    default: editing = true
    }
    if editing {
      owner.localIndexUpdating = true
      owner.localIndexWorker?.cancel()
      owner.cancelLocalQuery()
    }
    owner.queue.async {
      let (current, status, result) = action.run(handle.raw)
      DispatchQueue.main.async {
        guard owner.identityEpoch == epoch else { return }
        if editing {
          owner.localIndexUpdating = false
          owner.localIndexNextTick = .now()
          owner.localIndexQueue = status
        }
        usage = current
        feedback = result
      }
    }
  }
}
