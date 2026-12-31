import Foundation

// 只测试授权范围的等价性，完全脱离真实聊天、窗口事件和模型提案。
@main struct ApprovalTurnFixture {
  static func main() throws {
    let root = "/fixture/工作 区"
    var failures = 0
    func verify(_ title: String, _ valid: Bool) {
      print(valid ? "PASS" : "FAIL", title)
      if !valid { failures += 1 }
    }
    func classify(_ tool: String, _ path: String, key: String? = nil) -> TurnToolClass? {
      let field = key ?? (["write", "edit"].contains(tool) ? "file_path" : "path")
      let data = try! JSONSerialization.data(withJSONObject: [field: path])
      return TurnToolClass.classify(tool, String(decoding: data, as: UTF8.self), workspace: root)
    }
    let source = ToolApprovalAudit(via: "manual", firstApprovedAt: 1234, approvedBy: "fixture")
    for tool in ["write_file", "patch_file", "mkdir_workspace", "write", "edit"] {
      let rules = TurnClassAuthorizations()
      let absolute = classify(tool, root + "/甲/笔记 1")
      let relative = classify(tool, "甲/笔记 2")
      verify(tool + " absolute parent", absolute?.target == root + "/甲")
      verify(tool + " relative parent", relative?.target == root + "/甲")
      verify(tool + " both spellings", absolute != nil && absolute == relative)
      verify(tool + " direct child", classify(tool, root + "/一")?.target == root)
      if let absolute, let relative {
        verify(tool + " user rule", rules.remember(source, for: absolute, risk: "workspace-write"))
        let hit = rules.source(for: relative, risk: "workspace-write")
        verify(tool + " same parent", hit?.via == "turn_class" && hit?.firstApprovedAt == 1234)
        verify(tool + " no risk inheritance", rules.source(for: relative, risk: "host-effect") == nil)
        verify(tool + " separate parent", classify(tool, "乙/笔记") != absolute)
        verify(tool + " separate tool", classify(tool == "edit" ? "write" : "edit", "甲/笔记") != absolute)
        rules.invalidate()
        verify(tool + " cancelled", rules.source(for: relative, risk: "workspace-write") == nil)
        verify(tool + " new turn", TurnClassAuthorizations().source(for: absolute, risk: "workspace-write") == nil)
      }
      for path in [root, root+"2/笔记", "/other/文件", "../outside", root+"/甲/../乙/x", "甲/./x", "甲//x", "甲/", "甲/\0"] {
        verify(tool + " invalid path", classify(tool, path) == nil)
      }
    }
    verify("no field alias", classify("edit", "甲/x", key: "path") == nil)
    verify("no plugin scope", classify("extension", "甲/x") == nil)
    verify("no temporary scope", classify("temporary_path_access", "甲/x") == nil)
    verify("no literal control", classify("write_file", "甲/\nx") == nil)
    print("failures=\(failures)")
    if failures != 0 { exit(1) }
  }
}
