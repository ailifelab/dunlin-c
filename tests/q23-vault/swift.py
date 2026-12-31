"""从生产文件提取声明与操作函数。没有 SwiftUI 应用入口，不访问系统浏览器或真实钥匙串。"""
from hosts import (audit, binpath, build, deps, fingerprint, here, out, root, run, tools)

app = root/"dunlin-copilot/macos/Sources/DunlinApp"
providers = app/"Providers"
registry = "../Settings/ConfigRegistryStore"
credential = "../Platform/CredentialAndCallbacks"
plan = "PlanAccountView"
deep = "DeepSeekAccountView"
selection = "ProviderModelSelection"
settings = "ProviderConfigurationView"
inventory = "ModelInventoryField"
usage = "ProviderUsageView"


def section(name, start, end=None):
    path = (providers/(name+".swift")).resolve()
    text = path.read_text()
    first = text.index(start)
    last = text.index(end, first) if end else len(text)
    print("Swift", path.relative_to(root), text[:first].count("\n")+1, text[:last].count("\n")+1)
    return text[first:last]


def accounts():
    pieces = [section(plan, "private let silentPlanVault", "struct PlanAccountPanel:"),
              section(deep, "private let silentDeepSeekVault", "final class AccountAuthorizationSessions")]
    joined = "\n".join(pieces)
    for native, local in [("NSWorkspace.shared.open(url)", "(q23_open_url(url.absoluteString) != 0)"),
                          ("dc_plan_account_open(", "q23_plan("), ("dc_deepseek_account_open(", "q23_deep(")]:
        assert joined.count(native) == (2 if "NSWorkspace" in native else 1)
        joined = joined.replace(native, local)
    return joined


def assemble(native=False):
    source = [
        "import CDesktop\nimport SwiftUI\nimport Security\nimport Combine",
        section("Models", "struct ModelProfile:", "struct ContextPreferences:"),
        section("Models", "struct WorkspaceReply<", "struct ChatMetadata:"),
        section("Models", "struct NoData:", "struct DesktopIdentity:"),
        section(registry, "enum ProviderRetryPolicy:", "struct ConfigImportSource:"),
        section(credential, "enum ModelCredentialError:", "private func withModelVault"),
        section(credential, "private final class CredentialReadContext", "func writeCredential("),
        section("ProviderSettingsView", "struct OurFreeModelConnection", "struct ProviderAccountDetails:"),
        section(selection, "struct ProviderModelChoice:", "extension WorkspaceStore"),
        section(settings, "enum SettingsValidation", "  static func modelIssue(")+"}",
        section(inventory, "func fetchNativeModelInventory(", "  let token: String")+
        '  preconditionFailure("只允许账号目录夹具")\n}',
        section(inventory, "extension ModelProfile {", "struct SavedConnectionView:"),
        accounts(),
        "extension WorkspaceStore {",
        section(registry, "  nonisolated func loadConfiguration(", "  func configurationError("),
        section(selection, "  func saveProviderModels(", "struct ProviderModelSelection:"),
        "extension PlanPanel {", section(plan, "  private func save()"),
        "extension DeepPanel {", section(deep, "  private func installModel()"),
        "extension SelectionPanel {", section(selection, "  private func save()", "  private func load()"), "}",
        section(usage, "struct ProviderUsageSnapshot:", "struct ProviderUsageView:"),
        "enum ProviderUsageView {", section(usage, "  private struct Query:", "  init(provider:"),
        section(usage, "  nonisolated static func recoverySnapshot(", "struct OpenAIBillingLink:"),
        (here/"Host.swift").read_text(), (here/"Flow.swift").read_text()
    ]
    if native:
        source[0] += "\nimport LocalAuthentication"
        source[-2] = source[-2][source[-2].index("final class Callbacks:"):]
        source[-1] = source[-1].split("@main struct Checks")[0]
        source += [
            section(credential, "private func withModelVault", "func withAgentModelVault"),
            section(credential, "private func readModelVaultItem(", "func readEditorCredential("),
            section(credential, "func writeCredential(", "func configureMCPVault("),
            section(settings, "struct EditorCredentialTarget:", "struct CredentialDestinationConfirmation:"),
            "extension Editor {",
            section("ProviderSettingsView", "  private func readOFM(", "  private func field<"),
            section("ProviderSettingsView", "  private var secretChanged:", "  private func credentialTargetChanged()"),
            section("ProviderSettingsView", "  private var needsDestinationConfirmation:", "  private var candidate:"),
            section("ProviderSettingsView", "  private func save(allowInteraction:", "  private func remove()"), "}",
            (here/"Native.swift").read_text()
        ]
    file = out/("Native.swift" if native else "Logic.swift")
    file.write_text("\n".join(source))
    fingerprint(file)
    return file


if __name__ == "__main__":
    files = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
             "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    memory = build("memory", here/"memory.c")
    binary = binpath/"logic"
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"bridge.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         assemble(), *files, memory, *deps, "-o", binary])
    audit(binary)
