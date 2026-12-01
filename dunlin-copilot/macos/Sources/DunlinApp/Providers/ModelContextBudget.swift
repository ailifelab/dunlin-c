import CDesktop

enum ModelContextBudget {
  static func preview(_ capabilities: dc_context_capabilities, inputLimit: UInt64 = 0,
                      choice: Int?) -> dc_context_range? {
    var caps = capabilities
    var result = dc_context_range()
    let status = dc_context_editor_budget(&caps, choice == nil ? 0 : 1, Int64(choice ?? 0), &result)
    guard status == DC_CONTEXT_VALID else { return nil }
    if inputLimit > 0 {
      caps.selected_limit = result.selected
      guard dc_context_budget_with_input_limit(&caps, inputLimit, &result) == DC_CONTEXT_VALID else { return nil }
    }
    return result
  }
}
