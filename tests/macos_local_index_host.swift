import CDesktop
import Foundation

@main struct MacLocalIndexHostFixture {
  private static let queue = DispatchQueue(label: "dunlin.fixture.store")
  private static let bearer = "synthetic-fixture-secret"

  static func main() throws {
    let arguments = CommandLine.arguments
    let root = URL(fileURLWithPath: arguments[1], isDirectory: true)
    let primary = Int(arguments[2])!
    let other = Int(arguments[3])!
    let ownerDirectory = root.appendingPathComponent("owner", isDirectory: true)
    let nextDirectory = root.appendingPathComponent("next", isDirectory: true)
    var owner: NativeStoreReference? = try open(ownerDirectory, identity: "owner")
    let next = try open(nextDirectory, identity: "next")

    let original = settings(owner!)
    precondition(!original.enabled && original.epoch == 0)
    precondition(LocalIndexWorker(store: owner!, queue: queue, settings: original)
      .run(bearer: nil).0 == DC_INDEX_DISABLED)
    add(owner!, id: "first", text: "native first document")
    let binding = configure(owner!, port: primary)
    precondition(binding.credentialID(directory: ownerDirectory) != binding.credentialID(directory: nextDirectory))
    precondition(LocalIndexWorker(store: owner!, queue: queue, settings: binding)
      .run(bearer: bearer).0 == DC_INDEX_PUBLISHED)
    precondition(read(owner!, node: "first:chunk:0") == [0.5, -1.25])

    add(owner!, id: "held", text: "native delayed document")
    let cancelled = DispatchSemaphore(value: 0)
    do {
      let worker = LocalIndexWorker(store: owner!, queue: queue, settings: binding)
      DispatchQueue.global().async {
        precondition(worker.run(bearer: bearer).0 == DC_INDEX_CANCELLED)
        cancelled.signal()
      }
      let arrival = root.appendingPathComponent("arrived").path
      let deadline = DispatchTime.now() + .seconds(8)
      while !FileManager.default.fileExists(atPath: arrival) {
        precondition(DispatchTime.now() < deadline, "The held HTTP call did not arrive")
        Thread.sleep(forTimeInterval: 0.01)
      }
      let readDeadline = DispatchTime.now() + .seconds(1)
      precondition(!settings(next).enabled)
      precondition(DispatchTime.now() < readDeadline, "HTTP blocked the serialized store queue")
      worker.cancel()
      precondition(cancelled.wait(timeout: .now() + .seconds(3)) == .success)
    }
    precondition(read(owner!, node: "held:chunk:0") == nil)
    precondition(read(next, node: "held:chunk:0") == nil)

    let replacement = configure(owner!, port: other)
    precondition(replacement.credentialID(directory: ownerDirectory) != binding.credentialID(directory: ownerDirectory))
    precondition(LocalIndexWorker(store: owner!, queue: queue, settings: binding)
      .run(bearer: bearer).0 == DC_INDEX_STORE_FAILED)
    precondition(call(owner!, ["op": "local.configure", "enabled": false])["ok"] as? Bool == true)
    owner = nil
    owner = try open(ownerDirectory, identity: "owner")
    let disabled = settings(owner!)
    precondition(!disabled.enabled && disabled.model == replacement.model)
    precondition(LocalIndexWorker(store: owner!, queue: queue, settings: disabled)
      .run(bearer: nil).0 == DC_INDEX_DISABLED)
    print("PASS native Swift worker publishes, cancels, releases the store queue and binds the credential to settings")
  }

  private static func open(_ directory: URL, identity: String) throws -> NativeStoreReference {
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true,
                                            attributes: [.posixPermissions: 0o700])
    guard let raw = dc_open(directory.path) else { fatalError("Could not open isolated store") }
    precondition(dc_bind_identity(raw, identity) == 1)
    return NativeStoreReference(raw: raw)
  }

  private static func call(_ store: NativeStoreReference, _ request: [String: Any],
                           vector: Bool = true) -> [String: Any] {
    let body = try! JSONSerialization.data(withJSONObject: request)
    let wire = String(decoding: body, as: UTF8.self)
    return queue.sync {
      let reply = vector ? dc_knowledge_vector_call(store.raw, wire) : dc_knowledge_call(store.raw, wire)
      guard let reply else { fatalError("No reply") }
      defer { dc_free(reply) }
      return try! JSONSerialization.jsonObject(with: Data(String(cString: reply).utf8)) as! [String: Any]
    }
  }

  private static func settings(_ store: NativeStoreReference, request: [String: Any] = ["op": "local.settings"])
    -> LocalIndexSettings {
    let reply = call(store, request)
    precondition(reply["ok"] as? Bool == true)
    return try! JSONDecoder().decode(LocalIndexSettings.self, from: JSONSerialization.data(withJSONObject: reply["data"]!))
  }

  private static func configure(_ store: NativeStoreReference, port: Int) -> LocalIndexSettings {
    settings(store, request: ["op": "local.configure", "enabled": true, "wireModel": "fixture/embedding@1",
      "version": "fixture@1", "port": port, "ipv6": false, "dimensions": 2])
  }

  private static func add(_ store: NativeStoreReference, id: String, text: String) {
    let value = call(store, ["op": "knowledge.add", "id": id, "name": id, "text": text,
                            "scope": "global", "scopeID": ""], vector: false)
    precondition(value["ok"] as? Bool == true)
  }

  private static func read(_ store: NativeStoreReference, node: String) -> [Double]? {
    let reply = call(store, ["op": "read", "node": node, "scope": "global", "scopeID": ""])
    return (reply["data"] as? [String: Any])?["vector"] as? [Double]
  }
}
