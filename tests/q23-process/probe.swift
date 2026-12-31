import AppKit
import CDesktop
import SwiftUI

// 只记录原队列收到的请求数。请求体、处理和解码完全由生产方法执行。
@MainActor final class CountedQueue {
  private let serial: DispatchQueue
  private(set) var submitted = 0
  init(label: String) { serial = DispatchQueue(label:label) }
  func async(execute: @escaping @Sendable () -> Void) {
    submitted += 1
    serial.async(execute:execute)
  }
  func sync(execute: () -> Void) { serial.sync(execute:execute) }
}

// 私有宿主只提供原视图所需的窗口状态和调度。身份检查、请求、解码、服务和视图来自产品代码。
@MainActor final class WorkspaceStore: ObservableObject {
  var handle: NativeStoreReference?
  var currentIdentity: DesktopIdentity?
  var identityEpoch: Int64 = 0
  var inboundMCP: NativeMCPService?
  let rootDirectory: URL
  var directory: URL { URL(fileURLWithPath: currentIdentity!.directory) }
  let themeSurface = Color.gray
  let queue = CountedQueue(label: "q23.process.store")
  let agentMailQueue = CountedQueue(label: "q23.process.mail")
  let guestLocked = false, terminating = false
  let pendingIdentitySwitch: String? = nil
  init(_ root: URL) { rootDirectory = root }
}

typealias Object = [String: Any]

func send(_ output: Object) {
  let data = try! JSONSerialization.data(withJSONObject: output, options: .sortedKeys)
  FileHandle.standardOutput.write(data + Data([10]))
}

@MainActor final class Fixture {
  let store: WorkspaceStore
  let catalog: OpaquePointer

  init(_ path: String) {
    store = WorkspaceStore(URL(fileURLWithPath: path))
    catalog = dc_identity_open(path)!
  }

  func identities(_ op: Object) -> [DesktopIdentity] {
    let request = String(decoding: try! JSONSerialization.data(withJSONObject: op), as: UTF8.self)
    let result = store.decode(dc_identity_request(catalog, request), as: WorkspaceReply<[DesktopIdentity]>.self)!
    precondition(result.ok)
    return result.data!
  }

  func connect() -> Object {
    let id = identities(["op":"list"]).first(where: { $0.selected })!
    precondition(!id.hidden && id.kind != "guest")
    store.currentIdentity = id
    store.identityEpoch = id.epoch
    let raw = dc_open(id.directory)!
    precondition(dc_bind_identity(raw, id.id) != 0)
    let owner = NativeStoreReference(raw: raw)
    store.handle = owner
    if !CommandLine.arguments.contains("--no-service") {
      store.inboundMCP = NativeMCPService(store.directory, owner: owner)
      precondition(store.inboundMCP != nil, "native service unavailable")
    }
    return ["identity":id.id, "epoch":id.epoch, "directory":id.directory,
            "pid":ProcessInfo.processInfo.processIdentifier, "service":store.inboundMCP != nil]
  }

  func disconnect() {
    store.inboundMCP?.close()
    store.inboundMCP = nil
    store.handle = nil
  }

  // 通过 GUI 原工作队列查询。失去代次的结果必须被丢弃，不能更新新的身份。
  func status(_ mode: String) -> Object {
    let id = store.currentIdentity
    let oldEpoch = store.identityEpoch
    var answer: Object?
    if mode == "wrong" { store.currentIdentity = nil }
    var request: Object = ["op":"command.environment.status"]
    if mode == "extra" { request["extra"] = true }
    store.workspaceRequest(request, as: CommandEnvironmentStatus.self) { result in
      if let value = result.data {
        answer = ["ok":result.ok, "valid":value.isConsistent, "backend":value.backend.rawValue,
                  "local":["available":value.local.available, "reason":value.local.reason as Any] as Object]
      } else { answer = ["ok":result.ok, "error":result.error ?? "no_data"] }
    }
    if mode == "epoch" { store.identityEpoch += 1 }
    store.queue.sync {}
    var done = false
    DispatchQueue.main.async { done = true }
    spin { done }
    store.identityEpoch = oldEpoch
    store.currentIdentity = id
    return answer ?? ["ignored":true]
  }

  func spin(_ finished: () -> Bool) {
    let deadline = Date().addingTimeInterval(6)
    while !finished() && Date() < deadline {
      RunLoop.main.run(until: Date().addingTimeInterval(0.015))
    }
    precondition(finished(), "main queue timeout")
  }

  func dispatch(_ q: Object) -> Object {
    let op = q["op"] as! String
    let task = q["id"] as? String ?? ""
    let host = store.inboundMCP
    switch op {
    case "status": return status(q["mode"] as? String ?? "")
    case "window": return renderPanel(store)
    case "select":
      let id = q["identity"] as! String
      let epoch = store.identityEpoch
      disconnect()
      var rows = identities(["op":"list"])
      if !rows.contains(where: { $0.id == id }) {
        rows = identities(["op":"create","id":id,"name":"Synthetic","kind":"person","members":[]])
      }
      precondition(rows.contains { $0.selected && $0.epoch == epoch })
      _ = identities(["op":"select","id":id,"epoch":epoch])
      return connect()
    case "catalog": return ["ok":host!.catalog(q["rows"] as? Object, ready:q["ready"] as! Bool)]
    case "take": return ["work":host!.take() as Any]
    case "bind": return ["ok":host!.bind(task, chat:"fixture-chat", model:"fixture-model", project:"fixture-project")]
    case "phase": return ["ok":host!.phase(task, q["phase"] as! String)]
    case "cancelled": return ["cancelled":host!.cancelled(task)]
    case "finish":
      // 仅提交合成的宿主回执，绝不执行模型、工具或审批。
      let run = NativeMCPRun(service:host!,task:task,tools:"none")
      run.finish(q["result"] as! [String:String], secret:q["marker"] as? String ?? "")
      return ["recorded":task]
    case "detach":
      disconnect()
      return ["closed":true]
    case "attach":
      precondition(store.handle == nil)
      return connect()
    default: preconditionFailure("unknown fixture action")
    }
  }
}

@main struct ProcessProbe {
  @MainActor static func main() {
    let fixture = Fixture(CommandLine.arguments[1])
    send(fixture.connect())
    while let line = readLine() {
      let message = try! JSONSerialization.jsonObject(with: Data(line.utf8)) as! Object
      send(fixture.dispatch(message))
    }
    fixture.disconnect()
    dc_identity_close(fixture.catalog)
  }
}
