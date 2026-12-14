import Foundation
import CDesktop

// Compile alongside unchanged production Swift sources (excluding App.swift).
// UI and durable C audit acceptance remain separate integration checks.
@main struct TurnClassChecks {
  static func main() {
    func ssh(_ host: String, _ command: String, tool: String = "shell", port: Int = 22) -> TurnToolClass? {
      let text = "ssh -i/tmp/owned-key -oUserKnownHostsFile=/tmp/owned-known -p \(port) \(host) \(command)"
      let args = try! JSONSerialization.data(withJSONObject: ["command": text])
      return TurnToolClass.classify(tool, String(decoding: args, as: UTF8.self), workspace: "/tmp/owned")
    }
    let first = ssh("user@HOST", "echo FIRST")!
    let second = ssh("user@host", "echo SECOND; hostname")!
    precondition(first == second)
    precondition(first != ssh("user@other", "echo FIRST"))
    precondition(first != ssh("other@host", "echo FIRST"))
    precondition(first != ssh("user@host", "echo FIRST", port: 2222))
    precondition(ssh("host", "$(id)") == nil)
    precondition(TurnToolClass.classify("shell", "{\"command\":\"ssh -oProxyCommand=evil host true\"}", workspace: "/tmp/owned") == nil)
    func file(_ tool: String, _ path: String) -> TurnToolClass? {
      let args = try! JSONSerialization.data(withJSONObject: ["path": path, "text": UUID().uuidString])
      return TurnToolClass.classify(tool, String(decoding: args, as: UTF8.self), workspace: "/tmp/owned")
    }
    precondition(file("write_file", "a/first") == file("write_file", "a/second"))
    precondition(file("write_file", "a/first") != file("write_file", "b/first"))
    precondition(file("write_file", "a/first") != file("patch_file", "a/first"))
    precondition(file("write_file", "../outside") == nil && file("write_file", "/outside") == nil)
    let source = ToolApprovalAudit(via: "manual", firstApprovedAt: 1796601600000, approvedBy: "owned-identity")
    let rules = TurnClassAuthorizations()
    precondition(rules.source(for: first, risk: "remote-connect") == nil)
    precondition(rules.remember(source, for: first, risk: "remote-connect"))
    precondition(rules.source(for: first, risk: "host-effect") == nil)
    let hit = rules.source(for: second, risk: "remote-connect")!
    precondition(hit.via == "turn_class" && hit.firstApprovedAt == source.firstApprovedAt && hit.approvedBy == source.approvedBy)
    precondition(rules.source(for: ssh("different", "true")!, risk: "remote-connect") == nil)
    rules.invalidate()
    precondition(rules.source(for: first, risk: "remote-connect") == nil && !rules.remember(source, for: first, risk: "remote-connect"))
    precondition(TurnClassAuthorizations().source(for: first, risk: "remote-connect") == nil)
    func local(_ command: String) -> TurnToolClass? {
      let args = try! JSONSerialization.data(withJSONObject: ["command": command])
      return TurnToolClass.classify("shell", String(decoding: args, as: UTF8.self), workspace: "/tmp/owned")
    }
    // v2: Docker is exclusively a broker capability, including query commands.
    precondition(local("docker context ls") == nil)
    precondition(TurnToolClass.classify("docker_compose_up", "{\"compose_file\":\"compose.yml\"}", workspace: "/tmp/owned") != nil)
    precondition(local("docker run -v /:/host image") == nil)
    for command in ["rm -rf /tmp/owned", "pip install example", "brew install example", "export X=1", "X=1 date",
                    "echo $HOME", "echo $(id)", "echo x | head", "echo x; echo y", "sh -c 'date'",
                    "command rm -rf /tmp/owned", "exec rm -rf /tmp/owned"] {
      precondition(local(command) == nil, command)
    }
    // v2: outside-workspace ls cannot acquire a broad read-only target class.
    precondition(local("ls -la /System") != local("/bin/ls -a /System"))
    precondition(local("ls -la /System") != local("ls -la /Applications"))
    precondition(local("curl https://example.invalid/a") == local("curl https://example.invalid/b"))
    precondition(local("python3 --version") != nil)
    let box = Callbacks()
    precondition(box.turnClasses.remember(source, for: first, risk: "remote-connect"))
    precondition(box.recordApprovalAudit(hit, tool: "shell", arguments: "owned"))
    var raw: UnsafeMutablePointer<CChar>?
    precondition(box.takeApprovalAudit(tool: "shell", arguments: "wrong", output: &raw) == 0 && raw == nil)
    precondition(box.recordApprovalAudit(hit, tool: "shell", arguments: "owned"))
    precondition(box.takeApprovalAudit(tool: "shell", arguments: "owned", output: &raw) == 1 && raw != nil)
    let decoded = try! JSONDecoder().decode(ToolApprovalAudit.self, from: Data(String(cString: raw!).utf8))
    dc_free(raw); raw = nil
    precondition(decoded == hit)
    precondition(box.takeApprovalAudit(tool: "shell", arguments: "owned", output: &raw) == 1 && raw == nil)
    precondition(box.recordApprovalAudit(hit, tool: "shell", arguments: "owned"))
    box.cancel()
    precondition(box.isCancelled() && box.turnClasses.source(for: first, risk: "remote-connect") == nil)
    precondition(!box.turnClasses.remember(source, for: first, risk: "remote-connect"))
    precondition(box.takeApprovalAudit(tool: "shell", arguments: "owned", output: &raw) == 0 && raw == nil)
    precondition(!box.recordApprovalAudit(hit, tool: "shell", arguments: "owned"))
    weak var released: Callbacks?
    do {
      let scoped = Callbacks(); released = scoped
      precondition(scoped.turnClasses.remember(source, for: first, risk: "remote-connect"))
    }
    precondition(released == nil)
    print("PASS production local/SSH/file classification, full command equality, read-only targets, dangerous/expanded exclusion, provenance, one-shot audit, cancellation and owner release")
  }
}
