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
            ? "请检查模型名、版本、端口和向量维数。"
            : "本地索引设置未能更新。"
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
        self.localIndexMessage = saved ? "" : "未能更新钥匙串中的本地服务令牌。"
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
        failure = "后台无法读取本地索引令牌，请重新保存令牌或解锁钥匙串。"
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
          failure = transport == DC_EMBED_AUTH ? "本地嵌入服务拒绝了访问，请检查令牌。"
            : "本地嵌入请求失败。待办已保留，稍后重试。"
        case DC_INDEX_QUOTA:
          failure = "已达到向量索引配额。"
        case DC_INDEX_STORE_FAILED, DC_INDEX_INVALID:
          failure = "本地索引暂时不可用，稍后重试。"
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
  @State private var token = ""

  var body: some View {
    DisclosureGroup("本地语义索引") {
      VStack(alignment: .leading, spacing: 9) {
        Text("启用后，当前身份可索引的资料片段和知识库查询会发送到指定的本机嵌入服务。")
          .font(.callout).foregroundStyle(.secondary)
        if let settings = store.localIndexSettings {
          Text(settings.enabled ? ("已启用 · " + (settings.wireModel ?? "")) : "已关闭")
            .accessibilityIdentifier("knowledge.localIndex.state")
          if let queue = store.localIndexQueue, settings.enabled {
            Text(queue.paused ? "已暂停" : "待处理 \(queue.pending)\(queue.hasMorePending ? "+" : "") 项")
            if queue.scanAfter < queue.scanUntil { Text("正在扫描已有资料") }
          }
          TextField("模型名", text: $wireModel)
          TextField("模型版本", text: $version)
          HStack {
            TextField("端口", text: $port)
            TextField("向量维数", text: $dimensions)
          }
          Toggle("使用 IPv6 回环（::1）", isOn: $ipv6)
          HStack {
            Button(settings.enabled ? "更新模型设置" : "启用索引", action: enable)
              .disabled(!valid).accessibilityIdentifier("knowledge.localIndex.enable")
            if settings.enabled {
              Button("关闭索引") { store.changeLocalIndex(["op": "local.configure", "enabled": false]) }
                .accessibilityIdentifier("knowledge.localIndex.disable")
              if let queue = store.localIndexQueue {
                Button(queue.paused ? "恢复" : "暂停") { store.changeLocalIndex(pause: !queue.paused) }
                  .accessibilityIdentifier("knowledge.localIndex.pause")
              }
            }
          }
          if settings.model != nil {
            HStack {
              SecureField("本地服务令牌（可选）", text: $token)
              Button("保存令牌") { store.saveLocalIndexCredential(token) { if $0 { token = "" } } }
                .disabled(token.isEmpty)
              Button("移除令牌") { store.saveLocalIndexCredential("") { if $0 { token = "" } } }
            }
          }
        } else {
          Button("重新读取设置") { store.reloadLocalIndex() }
        }
        if !store.localIndexMessage.isEmpty {
          Text(store.localIndexMessage).font(.callout).foregroundStyle(.secondary)
        }
      }.padding(.vertical, 8).disabled(store.localIndexUpdating || store.busy)
    }
    .onAppear { fill(store.localIndexSettings) }
    .onChange(of: store.localIndexSettings?.model) { _, _ in fill(store.localIndexSettings) }
  }

  private var valid: Bool {
    !wireModel.isEmpty && !version.isEmpty &&
      Int(port).map { (1...65535).contains($0) } == true &&
      Int(dimensions).map { (1...4096).contains($0) } == true
  }

  private func enable() {
    guard valid, let port = Int(port), let dimensions = Int(dimensions) else { return }
    store.changeLocalIndex(["op": "local.configure", "enabled": true, "wireModel": wireModel,
                            "version": version, "port": port, "dimensions": dimensions, "ipv6": ipv6])
  }

  private func fill(_ settings: LocalIndexSettings?) {
    wireModel = settings?.wireModel ?? ""
    version = settings?.version ?? ""
    port = settings?.port.map(String.init) ?? ""
    dimensions = settings?.dimensions.map(String.init) ?? ""
    ipv6 = settings?.ipv6 ?? false
    token = ""
  }
}
