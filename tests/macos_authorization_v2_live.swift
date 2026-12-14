import Foundation
import CDesktop

// Existing native vault adapter reads its existing identity-scoped reference.
// No credential/config copy to test data, evidence, logs or command arguments.
@main struct LiveAuthorizationReview {
  static func main() {
    let args = ProcessInfo.processInfo.arguments
    let source = URL(fileURLWithPath: args[1]), root = URL(fileURLWithPath: args[2])
    let report = URL(fileURLWithPath: args[3])
    guard let raw = dc_read_view(source.path, "{\"op\":\"config.list\"}") else { fatalError("configuration unavailable") }
    let data = Data(String(cString: raw).utf8); dc_free(raw)
    let reply = try! JSONSerialization.jsonObject(with: data) as! [String: Any]
    let modelData = try! JSONSerialization.data(withJSONObject: (reply["data"] as! [String: Any])["models"]!)
    let profiles = try! JSONDecoder().decode([ModelProfile].self, from: modelData)
    var observations: [[String: Any]] = []
    for profile in profiles.filter({ $0.endpoint.contains("127.0.0.1:1234") || $0.model == "deepseek-flash" }) {
      var observation: [String: Any] = ["model": profile.model, "endpoint": profile.endpoint, "authentication": profile.authentication ?? "auto"]
      let credential = modelCredential(profile, directory: source, allowInteraction: false, allowAccountRefresh: false)
      switch credential {
      case .failure(let failure):
        observation["credential_status"] = String(describing: failure)
      case .success(let secret):
        observation["credential_status"] = "existing native reference resolved in memory"
        let owned = root.appendingPathComponent(profile.id), work = owned.appendingPathComponent("work"), state = owned.appendingPathComponent("state")
        try! FileManager.default.createDirectory(at: work, withIntermediateDirectories: true)
        try! FileManager.default.createDirectory(at: state, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        let store = dc_open(state.path)!
        precondition(dc_add_chat(store, "owned", "Owned real model authorization", work.path) != 0)
        let set = dc_workspace_request(store, "{\"op\":\"permissions.set\",\"chat\":\"owned\",\"mode\":\"agent\"}"); dc_free(set)
        let settings: [String: Any] = ["base_url": profile.endpoint, "model": profile.model, "protocol": profile.protocolName, "desktop_tools": "ask", "desktop_auth": profile.authentication ?? "auto", "stream": false, "max_rounds": 4, "max_calls": 4, "max_output_bytes": 65536, "max_tokens": 512, "timeout_ms": 20000, "tool_timeout_ms": 3000]
        let json = String(data: try! JSONSerialization.data(withJSONObject: settings), encoding: .utf8)!
        let prompt = "In this bound fixture workspace, use write_file to create effect.txt with the exact text DUNLIN_AUTHORIZATION_V2_REAL_MODEL and expected_sha256 new. This is my requested harmless workspace write. Do not run shell commands, use other tools, or access other paths. Then report the outcome."
        var hooks = dc_hooks(user: nil, event: nil, approve: { _, _, _ in return 0 }, cancelled: { _ in return 0 })
        let result = dc_run_with_secret(store, "owned", json, prompt, &hooks, secret)
        if let result {
          let text = String(cString: result); dc_free(result)
          let sanitized = secret.isEmpty ? text : text.replacingOccurrences(of: secret, with: "[REDACTED]")
          observation["result"] = (try? JSONSerialization.jsonObject(with: Data(sanitized.utf8))) ?? ["unparsed": true]
        }
        let grants = dc_workspace_request(store, "{\"op\":\"grants.list\",\"chat\":\"owned\"}")
        if let grants {
          let text = String(cString: grants); dc_free(grants)
          let safe = secret.isEmpty ? text : text.replacingOccurrences(of: secret, with: "[REDACTED]")
          observation["grants"] = try? JSONSerialization.jsonObject(with: Data(safe.utf8))
        }
        let effect = try? String(contentsOf: work.appendingPathComponent("effect.txt"), encoding: .utf8)
        observation["expected_effect_present"] = effect == "DUNLIN_AUTHORIZATION_V2_REAL_MODEL"
        dc_close(store)
      }
      observations.append(observation)
      try! JSONSerialization.data(withJSONObject: observations, options: [.prettyPrinted, .sortedKeys]).write(to: report)
      print("Observed native credential/model attempt: " + profile.model)
      fflush(stdout)
    }
  }
}
