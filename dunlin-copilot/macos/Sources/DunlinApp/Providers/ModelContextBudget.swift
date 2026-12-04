import CDesktop

enum ModelContextBudget {
  static func preview(_ capabilities: dc_context_capabilities, inputLimit: UInt64 = 0,
                      choice: Int?, protectedInput: UInt64? = nil) -> dc_context_range? {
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
