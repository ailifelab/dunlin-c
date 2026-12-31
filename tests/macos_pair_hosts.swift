import SwiftUI
import CDesktop

// 用两个并存的工作器核对主队列隔离，窗口层仅收集请求并投递固定测试决定。
final class Host: @unchecked Sendable {
  var identityEpoch = 1
  let route = "agents"
  var reloads = 0
  func reloadAgentJobs() {
    dispatchPrecondition(condition: .onQueue(.main))
    reloads += 1
  }
  var agentWorkers = [String: Callbacks]()
  var workerChildren = [String: String]()
  var agentApprovalRequests = [AgentApprovalRequest]()
  var labels = [String]()
  func presentAgentApproval() {
    dispatchPrecondition(condition: .onQueue(.main))
    guard agentApprovalRequests.count == 2 else { return }
    precondition(workerChildren == ["A": labels[2], "B": labels[3]])
    for request in agentApprovalRequests {
      let id = request.job.id
      precondition(request.sourceChat == "child"+id && request.sourceTask == "task"+id)
      precondition(request.arguments == id && request.tool == "fixture")
      precondition(request.origin?.generation == 3)
    }
    let first = agentApprovalRequests.first { $0.job.id == "A" }!
    let second = agentApprovalRequests.first { $0.job.id == "B" }!
    first.worker.cancel()
    first.finish(1)
    second.finish(1)
    second.finish(0)
  }
}

@main enum Check {
  static func main() throws {
    AppLanguage.shared.apply("zh-Hans")
    let host = Host()
    let rows = try String(contentsOfFile: "tests/macos_pair_hosts.txt", encoding: .utf8)
      .split(separator: "\n").map(String.init)
    host.labels = rows.compactMap(childAgentSummary)
    precondition(host.labels.count == 6)
    precondition(host.labels[0] == "子智能体共 2 · 运行中 2")
    precondition(host.labels[1] == "子智能体共 2 · #1 运行中 · #2 运行中")
    precondition(host.labels[2] == "子智能体共 2 · #1 运行中 · #2 完成")
    precondition(host.labels[3] == "子智能体共 2 · #1 失败 · #2 完成")
    precondition(host.labels[4] == "子智能体共 2 · #1 待核实 · #2 已取消")
    precondition(host.labels[5].hasSuffix("#8 待核实"))
    precondition(childAgentSummary("[\"cancel_requested\"]") == "子智能体共 1 · #1 正在取消")
    for label in host.labels {
      _ = Label(label, systemImage: "person.3").font(.caption.monospacedDigit())
        .accessibilityIdentifier("chat.agent.children")
      print(label)
    }
    if CommandLine.arguments.count == 3 && CommandLine.arguments[1] == "--tools" {
      let statuses = try String(contentsOfFile: CommandLine.arguments[2], encoding: .utf8)
        .split(separator: "\n").map { childAgentSummary(String($0))! }
      precondition(statuses.contains(host.labels[1]))
      precondition(statuses.last == "子智能体共 2 · #1 完成 · #2 完成")
      print("PASS project file tool events", statuses)
    }
    if CommandLine.arguments.count == 2 {
      let snapshots = try String(contentsOfFile: CommandLine.arguments[1], encoding: .utf8)
        .split(separator: "\n").map { childAgentSummary(String($0))! }
      precondition(snapshots.count == 8)
      precondition(snapshots[1] == "子智能体共 2 · #1 排队 · #2 排队")
      precondition([snapshots[3], snapshots[5], snapshots[7]] == Array(host.labels[1...3]))
      print("PASS scheduler projection", snapshots)
    }
    let group = DispatchGroup()
    for id in ["A", "B"] {
      let job = try JSONDecoder().decode(AgentJob.self, from: Data("""
        {"id":"\(id)","chat":"\(id)","project":"p\(id)","task":"root","model":"m","state":"running","outcome":"","parent":"","generation":1,"sequence":1}
        """.utf8))
      let unknown = job.stopMessage(status: "unknown", detail: #"[{"text":"private-child"}]"#)
      precondition(unknown.contains("root") && unknown.contains("子任务") && unknown.contains("不要重复执行"))
      precondition(!unknown.contains("private-child"))
      precondition(job.stopMessage(status: "failed", detail: "HTTP 503").contains("HTTP 503"))
      let box = Callbacks()
      let hooks = host.attach(job, box)
      DispatchQueue.global().async(group: group) {
        let source = """
          {"job":"child\(id)","chat":"child\(id)","task":"task\(id)","project":"p\(id)","generation":3}
          """
        hooks.event!(hooks.user, "agent.children", rows[0])
        hooks.event!(hooks.user, "agent.approval", source)
        hooks.event!(hooks.user, "agent.children.states", rows[id == "A" ? 2 : 3])
        hooks.event!(hooks.user, "agent.children.states", rows[6])
        let decision = hooks.approve!(hooks.user, "fixture", id)
        precondition(decision == (id == "A" ? 0 : 1))
        if id == "A" { precondition(hooks.approve!(hooks.user, "fixture", id) == 0) }
      }
    }
    group.notify(queue: .main) {
      precondition(host.agentApprovalRequests.count == 2)
      precondition(host.reloads == 2)
      print("PASS Swift two concurrent C hooks, independent progress, cancellation and single decision")
      exit(0)
    }
    DispatchQueue.global().asyncAfter(deadline: .now()+8) { fatalError("审批超时") }
    dispatchMain()
  }
}
