import CDesktop
import CryptoKit
import Foundation

struct LocalIndexSettings: Decodable, Equatable, Sendable {
  let enabled: Bool
  let epoch: Int64
  let wireModel, version, model: String?
  let port, dimensions: Int?
  let ipv6, requiresBearer: Bool?

  func credentialID(directory: URL) -> String? {
    guard let model else { return nil }
    return Self.credentialID(model: model, directory: directory)
  }

  static func credentialID(model: String, directory: URL) -> String {
    let bytes = Data((directory.standardizedFileURL.path + "\0" + model).utf8)
    let hash = SHA256.hash(data: bytes).map { String(format: "%02x", $0) }.joined()
    return "local-embedding:" + hash
  }
}

struct LocalIndexQueueStatus: Decodable, Sendable {
  let paused: Bool
  let pending: Int
  let hasMorePending: Bool
  let scanAfter, scanUntil: Int64
}

func withLocalEmbeddingVault<T>(directory: URL, _ body: (inout dc_model_vault) -> T) -> T {
  directory.path.withCString { path in
    var vault = dc_model_vault(user: UnsafeMutableRawPointer(mutating: path), load: { raw, model, token in
      guard let raw, let model, let token else { return 0 }
      let directory = URL(fileURLWithPath: String(cString: raw.assumingMemoryBound(to: CChar.self)))
      let key = LocalIndexSettings.credentialID(model: String(cString: model), directory: directory)
      switch readCredential(key, allowInteraction: false) {
      case .success(nil): token.pointee = nil; return 1
      case .success(let value?):
        token.pointee = strdup(value)
        return token.pointee == nil ? 0 : 1
      case .failure: return 0
      }
    }, save: nil)
    return body(&vault)
  }
}

final class LocalIndexWorker: @unchecked Sendable {
  private let store: NativeStoreReference
  private let queue: DispatchQueue
  private let settings: LocalIndexSettings?
  private let directory: URL?
  private var turnCancelled: (() -> Bool)?
  private let credentialReader: (String) -> Result<String?, ModelCredentialError>
  private var queryToken: UnsafeMutablePointer<CChar>?
  private let state = NSLock()
  private var cancelled = false

  init(store: NativeStoreReference, queue: DispatchQueue, settings: LocalIndexSettings? = nil,
       directory: URL? = nil,
       credentialReader: @escaping (String) -> Result<String?, ModelCredentialError> = {
         readCredential($0, allowInteraction: false)
       }) {
    self.store = store
    self.queue = queue
    self.settings = settings
    self.directory = directory
    self.credentialReader = credentialReader
  }

  func cancel() {
    state.withLock { cancelled = true }
  }

  private var stopped: Bool { state.withLock { cancelled } || turnCancelled?() == true }

  private func request(vector: Bool, wire: UnsafePointer<CChar>) -> UnsafeMutablePointer<CChar>? {
    queue.sync {
      guard !stopped else { return nil }
      if !vector { return dc_knowledge_call(store.raw, wire) }
      let reply = dc_knowledge_vector_call(store.raw, wire)
      if strcmp(wire, "{\"op\":\"local.settings\"}") == 0 {
        // The token was loaded for these settings. Do not send it to a changed target.
        guard let reply,
              let data = String(validatingCString: reply)?.data(using: .utf8),
              let current = try? JSONDecoder().decode(WorkspaceReply<LocalIndexSettings>.self, from: data),
              current.ok, current.data == settings else {
          dc_free(reply)
          return nil
        }
      }
      return reply
    }
  }

  private func callbacks() -> dc_index_callbacks {
    dc_index_callbacks(request: { raw, vector, wire in
        guard let raw, let wire else { return nil }
        return Unmanaged<LocalIndexWorker>.fromOpaque(raw).takeUnretainedValue()
          .request(vector: vector != 0, wire: wire)
      }, release: { _, wire in dc_free(wire) }, embed: nil, cancelled: { raw in
        guard let raw else { return 1 }
        return Unmanaged<LocalIndexWorker>.fromOpaque(raw).takeUnretainedValue().stopped ? 1 : 0
      })
  }

  func run(bearer: String?) -> (dc_index_tick_result, dc_embed_result) {
    withExtendedLifetime(self) {
      let context = Unmanaged.passUnretained(self).toOpaque()
      var transport = DC_EMBED_OK
      var callbacks = callbacks()
      let result: dc_index_tick_result
      if let bearer {
        result = bearer.withCString { dc_local_index_tick(&callbacks, context, $0, &transport) }
      } else {
        result = dc_local_index_tick(&callbacks, context, nil, &transport)
      }
      return (result, transport)
    }
  }

  private static let queryCredential: @convention(c) (
    UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UnsafeMutablePointer<UnsafePointer<CChar>?>?
  ) -> Int32 = { raw, model, token in
    guard let raw, let model, let token else { return 0 }
    let worker = Unmanaged<LocalIndexWorker>.fromOpaque(raw).takeUnretainedValue()
    guard let directory = worker.directory, !worker.stopped else { return 0 }
    let key = LocalIndexSettings.credentialID(model: String(cString: model), directory: directory)
    switch worker.credentialReader(key) {
    case .success(nil): return 1
    case .success(let value?):
      worker.queryToken = strdup(value)
      token.pointee = worker.queryToken.map { UnsafePointer($0) }
      return worker.queryToken == nil ? 0 : 1
    case .failure: return 0
    }
  }

  func query(_ page: String) -> UnsafeMutablePointer<CChar>? {
    withExtendedLifetime(self) {
      defer { free(queryToken); queryToken = nil }
      var callbacks = callbacks()
      return dc_local_index_query(&callbacks, Unmanaged.passUnretained(self).toOpaque(),
        page, Self.queryCredential)
    }
  }

  func prepareTurn(chat: String, prompt: String, cancelled: @escaping () -> Bool) -> String? {
    turnCancelled = cancelled
    return withExtendedLifetime(self) {
      defer { free(queryToken); queryToken = nil; turnCancelled = nil }
      var callbacks = callbacks()
      guard let packet = dc_local_index_prepare_agent(&callbacks,
        Unmanaged.passUnretained(self).toOpaque(), chat, prompt, Self.queryCredential)
      else { return nil }
      defer { dc_free(packet) }
      return String(validatingCString: packet)
    }
  }
}
