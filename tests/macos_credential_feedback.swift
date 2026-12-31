
var failures = 0
var count = 0
func check(_ message: String, _ label: String, _ expected: [String], _ unexpected: [String] = []) {
  count += 1
  if !expected.allSatisfy({ message.contains($0) }) || unexpected.contains(where: { message.contains($0) }) {
    failures += 1
    print("FAIL", label, message)
  }
}
func provider(_ code: Int?, _ error: String? = "test_http_error", status: String = "failed") -> String {
  ProviderConnectionTest(id: "fixture", providerID: "one", fingerprint: "fp", model: "model",
    status: status, started: 1, finished: 2, httpStatus: code, modelStatus: nil, durationMs: 0, error: error).message
}
func inventory(_ code: Int?, _ error: String? = "model_inventory_http_error", auth: String = "bearer") -> String {
  let probe = Probe()
  probe.observe(ModelProbe(httpStatus: code, error: error), Profile(authentication: auth))
  return probe.connectionStatus
}
let bearer = Profile(authentication: "bearer")
let unrelated = ["重填", "过期", "重新配置", "认证", "密钥", "登录"]
let hints = [(401, "认证"), (402, "计费"), (403, "权限"), (404, "地址"), (408, "超时"),
             (429, "限流"), (503, "稍后"), (307, "重定向")]
for (code, hint) in hints {
  let avoid = code == 401 ? ["过期", "重填"] : unrelated
  let expected = [hint, "HTTP \(code)"]
  check(provider(code), "服务商 \(code)", expected, avoid)
  check(inventory(code), "目录 \(code)", expected, avoid)
  for note in ["check endpoint, credentials and tool support", "check protocol, credentials and model capabilities"] {
    let text = "model HTTP \(code) (\(note))"
    check(chat(["status": "failed", "text": text], bearer), "聊天 \(code) \(note)", expected, avoid)
  }
}
check(provider(200, nil, status: "passed"), "成功", ["通过", "HTTP 200"])
check(provider(401, nil, status: "cancelled"), "取消", ["取消"], unrelated)
check(provider(401, nil, status: "interrupted"), "中断", ["中断"], unrelated)
check(provider(401, "test_transport_error"), "连接失败", ["网络"], unrelated)
check(provider(401, "test_timeout"), "超时", ["2 分钟"], unrelated)
check(provider(200, "test_protocol_error"), "协议", ["协议"], unrelated)
check(provider(429, "test_rate_limit"), "限流", ["限流"], unrelated)
check(provider(200, "test_unexpected_tool_call"), "意外工具", ["没有执行"], unrelated)
check(provider(200, "test_output_token_limit"), "输出上限", ["预算耗尽"], unrelated)
check(provider(nil, "opaque-fixture"), "未知错误", ["测试未通过"], unrelated + ["opaque-fixture"])
check(inventory(401, "model_inventory_transport_failed"), "中断的认证响应", ["网络"], unrelated)
check(inventory(403, "model_inventory_timeout"), "超时的拒绝响应", ["超时"], unrelated + ["权限"])
check(inventory(401, "cancelled"), "取消的认证响应", ["取消"], unrelated)
check(inventory(401, "model_inventory_exceeds_limit"), "响应超限", ["目录"], unrelated)
check(inventory(401, auth: "chatgpt-account"), "账号", ["账号"], ["密钥", "过期"])
check(inventory(401, auth: "none"), "匿名", ["认证方式"], ["密钥", "过期"])
check(inventory(401, auth: "bearer"), "带密钥", ["密钥", "地址"], ["过期", "重填"])
check(inventory(401, auth: "auto"), "按协议自动认证", ["密钥", "地址", "认证方式"], ["过期", "重填"])
check(inventory(nil, "configuration_revision_conflict"), "配置冲突", ["配置", "重新"], unrelated)
check(inventory(nil, "configuration_storage_error"), "配置读取", ["配置", "稍后"], unrelated)
check(inventory(nil, "credential_unavailable"), "钥匙串暂不可用", ["钥匙串"], ["过期", "重填"])
check(inventory(nil, "opaque-fixture"), "错误内容不透传", ["网络"], unrelated + ["opaque-fixture"])
let special = "model HTTP 401 (unrelated fixture)"
check(chat(["status": "failed", "text": special], bearer), "非内置错误", [special], ["密钥", "认证"])
check(chat(["status": "failed", "error": "account_token_expired"], bearer), "账号被拒", ["账号"], ["密钥"])
check(chat(["status": "failed", "error": "kimi_account_rejected"], bearer), "Kimi 被拒", ["Kimi"], ["密钥"])
print("checks=\(count) failures=\(failures)")
exit(failures == 0 ? 0 : 1)
