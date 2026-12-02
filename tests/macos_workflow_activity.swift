import CDesktop
import Foundation

private let progressEvent = "agent.workflow.progress"

private struct RunStatus: Decodable {
  let status: String
  let text: String?
}

private final class Observation {
  var labels: [String] = []
  var approvals: [String] = []
  var cancelled = false
  let stopsAtPhase: Bool

  init(stopsAtPhase: Bool) { self.stopsAtPhase = stopsAtPhase }
}

@main struct WorkflowActivityFixture {
  static func main() throws {
    let args = CommandLine.arguments
    let state = args[2]
    if args[1] == "reopen" {
      try readHistory(at: state)
      return
    }

    let endpoint = args[3]
    let assets = Bundle.main.resourceURL!.appendingPathComponent("ExtensionAssets").path
    let project = args[4]
    let node = args[5]
    guard let store = dc_open(state) else { fatalError("Cannot open isolated test store") }
    defer { dc_close(store) }

    try request(store, ["op": "extensions.assets", "path": assets])
    try request(store, ["op": "compat.enable", "node": node])
    let model: [String: Any] = [
      "id": "fixture", "name": "Fixture", "model": "local-fixture", "endpoint": endpoint,
      "protocolName": "chat", "authentication": "none", "maxOutput": 256,
    ]
    let config = try request(store, ["op": "config.save", "revision": 0,
                                     "providers": [], "models": [model]])
    let revision = config["revision"] as! Int
    try request(store, ["op": "projects.create", "id": "fixture", "name": "Workflow fixture",
                        "path": project, "instructions": "", "model": "fixture",
                        "policy": "ask", "context": []])
    let settings = try request(store, ["op": "config.model", "id": "fixture", "revision": revision])
    for (id, status, labels, approvals) in [
      ("success", "completed", ["工作流阶段：收集", "工作流子任务 1 已启动", "工作流子任务 1 已完成", "工作流阶段：整理"], ["workflow", "delegate_agent"]),
      ("stop", "failed", ["工作流阶段：准备"], ["workflow"]),
      ("unrecorded", "completed", ["工作流阶段：临时"], ["workflow"]),
    ] {
      if id == "unrecorded" {
        try request(store, ["op": "trace.config", "enabled": false])
      }
      try request(store, ["op": "agents.create", "id": id, "project": "fixture",
                          "model": "fixture", "task": id, "revision": revision])
      let observation = Observation(stopsAtPhase: id == "stop")
      var hooks = dc_hooks(
        user: Unmanaged.passUnretained(observation).toOpaque(),
        event: { context, name, text in
          guard let context, let name, let text else { return }
          let event = String(cString: name)
          guard event == progressEvent else { return }
          let observed = Unmanaged<Observation>.fromOpaque(context).takeUnretainedValue()
          if let label = agentActivityLabel(for: event, payload: String(cString: text)) {
            observed.labels.append(label)
            if observed.stopsAtPhase { observed.cancelled = true }
          }
        },
        approve: { context, tool, _ in
          guard let context, let tool else { return 0 }
          let name = String(cString: tool)
          let observed = Unmanaged<Observation>.fromOpaque(context).takeUnretainedValue()
          observed.approvals.append(name)
          return observed.cancelled ? 0 : (name == "workflow" || name == "delegate_agent" ? 1 : 0)
        },
        cancelled: { context in
          guard let context else { return 1 }
          return Unmanaged<Observation>.fromOpaque(context).takeUnretainedValue().cancelled ? 1 : 0
        })
      var runSettings = settings
      runSettings["stream"] = false
      runSettings["desktop_tools"] = "ask"
      let result = try decode(dc_agent_execute(store, id, encode(runSettings), "", &hooks), as: RunStatus.self)
      print("Live \(id): \(result.status), \(observation.labels), reviews \(observation.approvals)")
      guard result.status == status, observation.labels == labels, observation.approvals == approvals else { exit(1) }
      let stopNotice = workflowStopNotice(requested: observation.cancelled, status: result.status, detail: result.text)
      guard stopNotice == (id == "stop" ? "已请求停止，回合以失败结束。" : nil) else {
        print("Unexpected stop notice for \(id), runtime detail: \(result.text ?? "(none)")")
        exit(1)
      }
    }

    guard dc_add_chat(store, "other", "Unrelated fixture", project) != 0 else { exit(1) }
    let batch = #"""
      {"events":[{"type":"phase","title":"  两段\n标题 "},
      {"type":"agent-end","info":{"seq":2,"outcome":"failed","label":"PRIVATE_CHILD"}},
      {"type":"agent-end","info":{"seq":3,"outcome":"future-state"}},
      {"type":"log","message":"PRIVATE_LOG"}]}
      """#
    let body = try JSONDecoder().decode(JSONValue.self, from: Data(batch.utf8))
    guard workflowActivityLabels(in: body) == ["工作流阶段：两段 标题", "工作流子任务 2 失败"],
          workflowStopNotice(requested: false, status: "failed", detail: "cancelled") == nil,
          workflowStopNotice(requested: true, status: "unknown", detail: "cancelled") == nil,
          agentActivityLabel(for: progressEvent, payload: batch) == "工作流子任务 2 失败",
          agentActivityLabel(for: progressEvent, payload: #"{"events":[{"type":"log","message":"PRIVATE_LOG"}]}"#) == nil,
          agentActivityLabel(for: progressEvent, payload: "broken") == nil
    else { exit(1) }
    print("Filtered batch: last recognized child outcome; log-only and malformed batches are silent")
  }

  private static func readHistory(at state: String) throws {
    func read<T: Decodable>(_ fields: [String: Any], as type: T.Type) throws -> WorkspaceReply<T> {
      try decode(dc_read_view(state, encode(fields)), as: WorkspaceReply<T>.self)
    }

    for (id, status, labels) in [
      ("success", "completed", ["工作流阶段：收集", "工作流子任务 1 已启动", "工作流子任务 1 已完成", "工作流阶段：整理"]),
      ("stop", "failed", ["工作流阶段：准备"]),
    ] {
      let chat = "agent-" + id
      let segments = try read(["op": "trace.segments", "chat": chat], as: TrajectoryPage<TrajectorySegment>.self)
      guard let segment = segments.data?.items.first, segment.status == status else { exit(1) }
      let events = try read(["op": "trace.events", "chat": chat, "segment": segment.id, "kind": progressEvent],
                            as: TrajectoryPage<TrajectoryEvent>.self)
      guard let rows = events.data?.items.sorted(by: { $0.id < $1.id }),
            rows.flatMap(\.workflowActivity) == labels,
            rows.allSatisfy({ $0.title == ($0.workflowActivity.last ?? "工作流进度") })
      else { exit(1) }
      let crossChat = try read(["op": "trace.events", "chat": "other", "segment": segment.id, "kind": progressEvent],
                               as: TrajectoryPage<TrajectoryEvent>.self)
      guard !crossChat.ok, crossChat.data == nil else { exit(1) }
      if id == "stop" {
        let receipts = try read(["op": "tools.list", "chat": chat], as: TrajectoryPage<ToolRecord>.self)
        guard let item = receipts.data?.items.first,
              item.name == "workflow", item.result == "cancelled", item.outcome == "failed" else { exit(1) }
        print("Cold stop receipt: recorded cancellation detail; runtime failure retained")
      }
      print("Cold \(id): \(segment.status), \(labels); unrelated chat denied")
    }
    for chat in ["agent-unrecorded", "other"] {
      let segments = try read(["op": "trace.segments", "chat": chat], as: TrajectoryPage<TrajectorySegment>.self)
      guard segments.ok, segments.data?.items.isEmpty == true else { exit(1) }
    }
    print("Cold: no segments for unrecorded run or unrelated chat")
  }

  @discardableResult
  private static func request(_ store: OpaquePointer, _ fields: [String: Any]) throws -> [String: Any] {
    guard let raw = dc_workspace_request(store, try encode(fields)) else { fatalError("No workspace reply") }
    defer { dc_free(raw) }
    let reply = try JSONSerialization.jsonObject(with: Data(String(cString: raw).utf8)) as! [String: Any]
    guard reply["ok"] as? Bool == true else { fatalError("Request failed: \(fields["op"] ?? "?") \(reply)") }
    return reply["data"] as? [String: Any] ?? [:]
  }

  private static func encode(_ fields: [String: Any]) throws -> String {
    String(decoding: try JSONSerialization.data(withJSONObject: fields), as: UTF8.self)
  }

  private static func decode<T: Decodable>(_ raw: UnsafeMutablePointer<CChar>?, as type: T.Type) throws -> T {
    guard let raw else { fatalError("No C result") }
    defer { dc_free(raw) }
    return try JSONDecoder().decode(type, from: Data(String(cString: raw).utf8))
  }
}
