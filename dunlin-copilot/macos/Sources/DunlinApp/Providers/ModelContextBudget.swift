import CDesktop

enum ModelContextBudget {
  static func preview(_ capabilities: dc_context_capabilities, inputLimit: UInt64 = 0,
                      choice: Int?, protectedInput: UInt64? = nil,
                      providerDefaultOutput: Bool = false) -> dc_context_range? {
    // 单看能力数字无法知道协议是否允许省略输出上限。只有已校验的模型配置能选用默认输出。
    guard capabilities.requested_output > 0 || providerDefaultOutput else { return nil }
    var caps = capabilities
    var result = dc_context_range()
    let status = dc_context_editor_budget(&caps, choice == nil ? 0 : 1, Int64(choice ?? 0), &result)
    guard status == DC_CONTEXT_VALID else { return nil }
    // First validate the largest possible window. A protected floor cannot turn
    // an impossible input ceiling or overflowing sum into a usable editor range.
    if let protectedInput {
      caps.selected_limit = result.maximum
      var upper = dc_context_range()
      guard dc_context_budget_with_protected_input(&caps, inputLimit, protectedInput, &upper)
        == DC_CONTEXT_VALID else { return nil }
      caps.selected_limit = max(result.selected, upper.minimum)
      guard dc_context_budget_with_protected_input(&caps, inputLimit, protectedInput, &result)
        == DC_CONTEXT_VALID else { return nil }
    } else if inputLimit > 0 {
      caps.selected_limit = result.selected
      guard dc_context_budget_with_input_limit(&caps, inputLimit, &result) == DC_CONTEXT_VALID else { return nil }
    }
    return result
  }
}
