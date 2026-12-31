import SwiftUI

struct ConfigImportView: View {
  @EnvironmentObject var store: WorkspaceStore
  let plan: ConfigImportPlan
  @State private var error = ""
  private func protocolLabel(_ value: String) -> String {
    switch value {
    case "chat": return "Chat Completions"
    case "responses": return "Responses"
    case "anthropic": return "Anthropic Messages"
    case "ollama": return "Ollama"
    case "gemini": return "Gemini"
    default: return value
    }
  }
  private func mapping(_ source: String, _ destination: String) -> some View {
    HStack(alignment: .firstTextBaseline, spacing: 18) {
      Text(source).font(.callout.monospaced())
        .frame(maxWidth: .infinity, alignment: .leading)
      Text(destination).font(.callout)
        .frame(maxWidth: .infinity, alignment: .leading)
    }
    .accessibilityElement(children: .combine)
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      Label(appText("config_import.static_check_passed_cb4d0e26d"), systemImage: "checkmark.circle.fill")
        .font(.callout.weight(.medium)).foregroundStyle(store.themeTint)
        .padding(.horizontal, 12).padding(.vertical, 7)
        .background(store.themeTint.opacity(0.10), in: Capsule())
      Text(appText("config_import.field_map_original_configurati_63860f938")).font(.headline)
      VStack(alignment: .leading, spacing: 12) {
        ForEach(plan.providers) { provider in
          let source = plan.sourceProviders?[provider.id]
          mapping(source?.path ?? appText("settings.providers"), appText("config_import.new_service_provider_d04b5070e") + provider.name + " · " + (provider.routeID ?? provider.id))
          if let source {
            mapping(source.api, appText("config_import.agreement_c62cf427b") + protocolLabel(provider.protocolName))
          }
          mapping(appText("config_import.connection_address_dc1132540"), provider.endpoint)
          if let reference = provider.keyEnvironment {
            mapping("apiKeyEnv = " + reference, appText("config_import.do_read_1a08d5e24"))
          }
          ForEach(Array(plan.models.filter { $0.providerID == provider.id }.enumerated()), id: \.element.id) { index, model in
            mapping(source == nil ? model.model : "models[\(index)].id = \(model.model)", appText("config_import.new_model_66fadfbe3") + model.name)
          }
        }
        ForEach(plan.models.filter { $0.providerID == nil }) { model in
          mapping(model.model, appText("config_import.new_model_66fadfbe3") + model.name)
          mapping(protocolLabel(model.protocolName), model.endpoint)
        }
        if !plan.warnings.isEmpty {
          VStack(alignment: .leading, spacing: 6) {
            Text(appText("config_import.import_description_4cb2c8c43")).font(.headline)
            ForEach(Array(plan.warnings.enumerated()), id: \.offset) { _, warning in
              Text(configImportWarning(warning)).font(.callout).foregroundStyle(.secondary)
            }
          }
        }
      }.padding(16).frame(maxWidth: .infinity, alignment: .leading)
        .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      VStack(alignment: .leading, spacing: 6) {
        Text(appText("config_import.connection_settings_still_1c66b475b")).font(.headline)
        Text(appText("config_import.there_chats_default_b28e90b34")).font(.callout).foregroundStyle(.secondary)
      }.padding(14).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
      if !error.isEmpty {
        Text(error).foregroundStyle(.red).accessibilityIdentifier("config.import.error")
      }
      HStack {
        Spacer()
        Button(appText("config_import.back_check_84eef12f2")) { store.configImportPlan = nil }.keyboardShortcut(.cancelAction).accessibilityIdentifier("config.import.back")
        Button(store.configSaving ? appText("config_import.applying_7c6fb681d") : appText("skills.confirm_import_4a8d6841b")) {
          store.applyConfiguration(plan) { message in
            if let message { error = message }
          }
        }.buttonStyle(.borderedProminent).disabled(store.configSaving).accessibilityIdentifier(
          "config.import.confirm")
      }
    }.frame(maxWidth: .infinity, alignment: .topLeading)
  }
}
