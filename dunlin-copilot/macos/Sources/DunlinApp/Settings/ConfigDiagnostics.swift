import Foundation

func configDiagnosticMessage(_ diagnostic: ConfigDiagnostic) -> String {
  let messages: [String: String] = [
    "static_syntax": appText("config_diagnostics.check_indents_quotation_marks_979e21245"),
    "static_limit": appText("config_diagnostics.configures_more_size_75ef64d7d"),
    "static_tag": appText("config_diagnostics.yaml_visible_tabs_02a00161e"),
    "static_alias": appText("config_diagnostics.do_support_anchors_references_79844f694"),
    "static_duplicate": appText("config_diagnostics.save_only_field_563e53ac7"),
    "static_key": appText("config_diagnostics.configure_field_names_must_ca33fb2f5"),
    "static_document": appText("config_diagnostics.accepts_only_single_yaml_compa_75376ef97"),
    "static_root": appText("config_diagnostics.configure_top_layer_must_504631be5"),
    "static_encoding": appText("config_diagnostics.use_utf_which_contain_644d9a8d3"),
    "static_memory": appText("config_diagnostics.local_resolution_inadequate_195ac4ead"),
    "explicit_models_required": appText("config_diagnostics.visible_models_list_required_b7fd03424"),
    "explicit_providers_required": appText("config_diagnostics.visible_list_service_72256ad36"),
    "explicit_protocol_required": appText("config_diagnostics.fill_supported_5cc2650ce"),
    "explicit_endpoint_required": appText("config_diagnostics.fill_active_3e78670f0"),
    "unsupported_field": appText("config_diagnostics.field_does_support_7711040ad"),
    "dynamic_include_not_supported": appText("config_diagnostics.do_execute_dynamic_include_198267bc0"),
    "object_required": appText("config_diagnostics.here_need_configure_7fea4f55b"),
    "invalid_route": appText("config_diagnostics.route_id_only_supports_bit_1a73f4aa6"),
    "invalid_name": appText("config_diagnostics.fill_valid_display_d6c672cbc"),
    "invalid_credential_reference": appText("config_diagnostics.documented_reference_format_in_254f24aae"),
    "duplicate_provider_route": appText("config_diagnostics.there_duplicate_service_route_18d388981"),
    "duplicate_model_id": appText("config_diagnostics.same_service_provider_model_041aa75e2"),
    "explicit_model_id_required": appText("config_diagnostics.each_model_requires_visible_st_8777bdee2"),
    "model_protocol_override_not_supported": appText("config_diagnostics.break_down_models_1c8f6cef6"),
    "invalid_capability": appText("config_diagnostics.type_value_512a32a4e"),
    "unsupported_modality": appText("config_diagnostics.model_path_245913740"),
    "text_modality_required": appText("config_diagnostics.chat_model_requires_statement_17305bf69"),
    "invalid_output_limit": appText("config_diagnostics.maximum_output_cap_invalid_7ca539f00"),
    "invalid_context_window": appText("config_diagnostics.model_context_window_invalid_0c1ba6e93"),
    "configuration_limit": appText("config_diagnostics.import_lists_exceed_maximum_00da893e1"),
    "plugin_id_required": appText("config_diagnostics.dsh_static_list_requires_visib_9e7caa0ac"),
    "invalid_disabled_flag": appText("config_diagnostics.disabled_must_boolean_value_44c8e74a5"),
    "multiple_provider_blocks_not_supported": appText("config_diagnostics.merge_several_llm_pi_eed7ac817"),
  ]
  var message = messages[diagnostic.code] ?? appText("config_diagnostics.configure_fields_mapped_5e4d066c9")
  if let path = diagnostic.path { message += appText("config_diagnostics.location_04ef64f3d", "\(path)") }
  if let line = diagnostic.line, line > 0 {
    message += appText("config_diagnostics.line_column_a042f12a1", "\(line)", "\(diagnostic.column ?? 1)")
  }
  return message
}
func configImportWarning(_ code: String) -> String {
  switch code {
  case "credential_value_omitted", "Credential value omitted; enter it separately in Keychain.":
    return appText("config_diagnostics.key_value_05266ef91")
  case "imported_routes_are_new": return appText("config_diagnostics.new_identities_used_1c080aef7")
  case "provider_alias_renamed": return appText("config_diagnostics.service_provider_same_0d4f31d32")
  case "default_model_not_replaced": return appText("config_diagnostics.replace_be13d4a4c")
  case "pricing_not_imported": return appText("config_diagnostics.pricing_data_neither_imported_9d19f3871")
  case "plugin_declaration_not_installed": return appText("config_diagnostics.other_plugins_declare_they_e81f6b6de")
  case "static_dsh_subset_only": return appText("config_diagnostics.only_supported_static_dsh_serv_6dd7a8a18")
  case "static_runtime_subset_only": return appText("config_diagnostics.imports_only_model_parameters__97ebb66ca")
  case "reasoning_effort is not imported by this static subset.":
    return appText("config_diagnostics.request_options_29c30ac7b")
  default: return code
  }
}
