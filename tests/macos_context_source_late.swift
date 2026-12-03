import CDesktop
import CryptoKit
import Foundation
import SwiftUI

// Detached backing for the actual picker's @State properties. No NSApplication,
// window, accessibility API or synthetic input is created by this executable.
@propertyWrapper final class LateState<Value>: DynamicProperty {
  var wrappedValue: Value
  var projectedValue: Binding<Value> {
    Binding(get: { self.wrappedValue }, set: { self.wrappedValue = $0 })
  }
  init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
  convenience init() where Value: ExpressibleByNilLiteral { self.init(wrappedValue: nil) }
}

@MainActor enum LateDelivery {
  enum Phase: String { case before, after }
  struct Held {
    let operation: String
    let epoch: Int64
    let deliver: () -> Void
  }
  static var phase = Phase.before
  static var remaining = 0
  static var held: [Held] = []
  static var admitted: [Int64: Int] = [:]
  static var requests = 0

  static func arm(_ phase: Phase) {
    precondition(held.isEmpty && remaining == 0)
    self.phase = phase
    remaining = 2
  }
  static func schedule(_ at: Phase, body: [String: Any], epoch: Int64, ok: Bool,
                       deliver: @escaping () -> Void) {
    if at == .before { requests += 1 }
    if at == .after { admitted[epoch, default: 0] += 1 }
    let op = body["op"] as? String ?? ""
    if at == phase && remaining > 0 && ["context.sources", "context.record"].contains(op) {
      precondition(ok, "only real successful C replies may be held")
      precondition(body["chat"] as? String == "chat" && body["id"] as? Int64 == 1)
      held.append(Held(operation: op, epoch: epoch, deliver: deliver))
      remaining -= 1
      print("HELD \(at.rawValue) \(op) epoch=\(epoch) ok=\(ok)")
    } else { deliver() }
  }
  static func release() {
    precondition(remaining == 0 && held.count == 2)
    let replies = held.reversed()
    held = []
    for reply in replies {
      print("RELEASE \(reply.operation) captured-epoch=\(reply.epoch)")
      reply.deliver()
    }
  }
}

private struct Failure: Error, CustomStringConvertible { let description: String }
@MainActor private func check(_ value: Bool, _ message: String) throws {
  if !value { throw Failure(description: message) }
}
@MainActor private func wait(_ message: String, _ predicate: () -> Bool) async throws {
  let deadline = ContinuousClock.now + .seconds(5)
  while !predicate() {
    if ContinuousClock.now >= deadline { throw Failure(description: "timeout: " + message) }
    try await Task.sleep(for: .milliseconds(5))
  }
}

@main private struct ContextLateRegression {
  @MainActor static func main() async {
    do {
      try await run()
      print("PASS headless production request/picker gates, same chat/record IDs, no UI or model dispatch")
    } catch {
      print("FAIL \(error)")
      exit(1)
    }
  }

  @MainActor static func run() async throws {
    let args = CommandLine.arguments
    try check(args.count == 4 && args[1] == "--data-dir", "explicit isolated data directory required")
    let directory = URL(fileURLWithPath: args[2], isDirectory: true).standardizedFileURL
    try check(directory.path.contains("/build/desktop/") && directory.path.contains("/work/"), "unowned data directory")
    let negative = args[3] == "negative-control"
    let store = WorkspaceStore()
    try check(store.handle == nil && store.rootDirectory == directory, "fixture must not bootstrap host services")
    guard let catalog = dc_identity_open(directory.path) else { throw Failure(description: "catalog open") }
    store.identityCatalog = NativeIdentityReference(raw: catalog)
    guard let rows = store.decode(dc_identity_request(catalog, "{\"op\":\"list\"}"),
                                  as: WorkspaceReply<[DesktopIdentity]>.self)?.data,
          let a = rows.first(where: { $0.selected }),
          let b = rows.first(where: { !$0.selected }), rows.count == 2,
          let raw = dc_open(a.directory), dc_bind_identity(raw, a.id) != 0
    else { throw Failure(description: "two synthetic identities unavailable") }
    store.identities = rows
    store.handle = NativeStoreReference(raw: raw)
    store.directory = URL(fileURLWithPath: a.directory, isDirectory: true)
    store.identityEpoch = a.epoch
    store.selected = "chat"
    let picker = ContextSettingsView(store: store, openStrategies: {})

    func drain() async {
      await withCheckedContinuation { continuation in
        store.queue.async { continuation.resume() }
      }
      await Task.yield()
    }
    func reviseA(_ version: String) async throws {
      try check(store.currentIdentity?.id == b.id, "revise only the inactive owned identity A")
      guard let python = ProcessInfo.processInfo.environment["DUNLIN_LATE_PYTHON"],
            let runner = ProcessInfo.processInfo.environment["DUNLIN_LATE_RUNNER"] else {
        throw Failure(description: "missing fixture SQL worker")
      }
      let worker = Process()
      worker.executableURL = URL(fileURLWithPath: python)
      worker.arguments = ["-B", runner, "--revise-a", a.directory, version]
      try worker.run()
      do { try await wait("bounded inactive-identity SQL worker") { !worker.isRunning } }
      catch { worker.terminate(); throw error }
      try check(worker.terminationStatus == 0, "inactive A revision failed")
    }
    func change(to id: String) async throws {
      guard let target = store.identities.first(where: { $0.id == id && !$0.selected }) else {
        throw Failure(description: "missing inactive target")
      }
      let epoch = store.identityEpoch
      store.selectSettledIdentity(target)
      try await wait("production identity transaction") {
        !store.busy && store.currentIdentity?.id == id && store.identityEpoch != epoch
      }
      try check(store.reincludeSelections.isEmpty, "production identity switch retained reviewed selection")
      // No SwiftUI host is mounted: explicitly invoke the same reload method
      // used by the production selected/identity onChange handlers.
      picker.reload()
      try check(picker.lateReading == nil && picker.latePreviewText == nil && picker.lateSummary.isEmpty,
                "lifecycle reload retained an open preview")
      store.selected = "chat"
      picker.reload()
      try await wait("same chat/record in target identity") { picker.lateRows.first?.id == 1 }
      print("SWITCH \(id) epoch=\(store.identityEpoch); chat=chat record=1; selection cleared")
    }
    func open(_ label: String) async throws {
      picker.reload()
      try await wait("current compaction catalog") { picker.lateRows.first?.id == 1 }
      picker.lateOpen(picker.lateRows[0])
      try await wait("current successful source and summary") {
        picker.lateSummary == label + "-summary" && picker.lateSources.count == 1
      }
      try check(picker.lateSources[0].hasPrefix(label + "-source"), "current C source mismatch")
      picker.latePreviewFirst()
      try check(picker.latePreviewText == picker.lateSources[0], "production preview action did not show the complete current source")
    }
    func apply() throws {
      guard let row = picker.lateRows.first else { throw Failure(description: "missing selected record") }
      picker.lateSelectFirst()
      let count = LateDelivery.requests
      picker.lateApply(row)
      try check(store.reincludeSelections["chat"]?.record == 1 && store.reincludeSelections["chat"]?.digests.count == 1,
                "production Apply did not stage the selected source")
      try check(LateDelivery.requests == count, "preview/apply dispatched an unexpected request")
    }

    // Positive control: all three real actions work without a view/window.
    try await open("A-old")
    try apply()
    print("PASS same-epoch C source, summary, full preview and Apply positive control")

    for phase in [LateDelivery.Phase.before, .after] {
      for returnsToA in [false, true] {
        if store.currentIdentity?.id == a.id { try await change(to: b.id) }
        try await reviseA("old")
        try await change(to: a.id)
        try await open("A-old")
        try apply()
        let oldEpoch = store.identityEpoch
        LateDelivery.arm(phase)
        picker.lateOpen(picker.lateRows[0])
        try await wait("two actual successful A replies held") { LateDelivery.held.count == 2 }
        await drain()
        let admitted = LateDelivery.admitted[oldEpoch, default: 0]
        try check(Set(LateDelivery.held.map(\.operation)) == ["context.sources", "context.record"], "wrong held operations")
        try await change(to: b.id)
        if returnsToA {
          // Same IDs, different genuine C source and summary in the next A epoch.
          // This makes an illicit overwrite observable even after A->B->A.
          try await reviseA("new")
          try await change(to: a.id)
        }
        let label = returnsToA ? "A-new" : "B-old"
        try await open(label)
        let sources = picker.lateSources
        let preview = picker.latePreviewText
        let summary = picker.lateSummary
        let newEpoch = store.identityEpoch
        try check(newEpoch != oldEpoch, "ABA fixture reused old epoch")
        // Known-bad host input, not a rewritten production guard. The negative
        // process must trip the exact stale-picker assertion below.
        if negative && phase == .before && !returnsToA { store.identityEpoch = oldEpoch }
        LateDelivery.release()
        await drain()
        try check(picker.lateSummary == summary && picker.lateSources == sources && picker.latePreviewText == preview,
                  "stale reply changed picker after \(returnsToA ? "A->B->A" : "A->B") \(phase.rawValue)")
        if phase == .before {
          try check(LateDelivery.admitted[oldEpoch, default: 0] == admitted,
                    "stale callback passed production request epoch gate")
        }
        try check(store.identityEpoch == newEpoch, "host epoch unexpectedly changed")
        try check(store.reincludeSelections.isEmpty, "old callback restaged a selection")
        try apply()
        let selected = store.reincludeSelections["chat"]!.digests[0]
        let digest = SHA256.hash(data: Data(sources[0].utf8)).map { String(format: "%02x", $0) }.joined()
        let expected = (returnsToA ? "2:" : "0:") + digest
        try check(sources[0].hasPrefix(label + "-source") && selected == expected,
                  "Apply staged a foreign or stale original")
        print("PASS \(phase.rawValue)-gate \(returnsToA ? "A->B->A" : "A->B"): captured epoch \(oldEpoch), current \(newEpoch), same IDs, exact current preview/selection")
      }
    }
    await drain()
    try check(LateDelivery.held.isEmpty && LateDelivery.remaining == 0, "unreleased fixture callback")
    store.handle = nil
    store.identityCatalog = nil
  }
}
