"""按符号边界编译 Mac 设置实际实现，不启动主应用。"""
import sys, hashlib, subprocess, os
from pathlib import Path
base, lib = map(Path,sys.argv[1:])
here=Path(__file__).resolve().parent
a=Path("dunlin-copilot/macos/Sources/DunlinApp")
p=a/"Providers"
def part(name,start,end=None):
    text=(p/(name+".swift")).read_text()
    lo=text.index(start)
    return text[lo:text.index(end,lo) if end else None]
reg="../Settings/ConfigRegistryStore"
ws="../Workspace/WorkspaceStore"
identity="../Platform/IdentityStore"
# 旧 SDK 只能与 mac1 的设置声明及同批 Swift 片段配套，避免混用开发中接口。
module=a.parent/"CDesktop"
snapshot=Path("reports/q23/models/fix").resolve()
legacy=lib.parent.name=="q23-a"
if legacy:
    import re
    source=(module/"module.modulemap").read_text()
    def header(match):
        path=(module/match[1]).resolve()
        if path.name=="desktop.h": path=snapshot/"mac1-desktop.h"
        return 'header "'+str(path)+'"'
    (base/"module.modulemap").write_text(re.sub(r'header "([^"]+)"',header,source))
    module=base
main=base/"Logic.swift"
main.write_text("\n".join([
"import CDesktop\nimport SwiftUI",
part("Models","struct ModelProfile:","struct ProjectFile:"),
part("Models","struct WorkspaceReply<","struct DesktopIdentity:"),
part("Models","struct ModelProbe:","struct HistoryIndexStatus:"),
part(reg,"enum ProviderRetryPolicy:","  func providerInUse("),
part(reg,"  func deleteConfiguration(","    let alert = NSAlert()"),
"""    guard confirmFixtureRemoval else { return }
    let epochAtReview = epoch
    precondition(epochAtReview == identityEpoch)""",
part(reg,"    guard epoch == identityEpoch, revision == configRevision else","  func applyModelCapabilities("),
part(reg,"  nonisolated func credentialRetained(","  nonisolated func turnCredential("),
part(reg,"  nonisolated func loadConfiguration(","  func testProvider("),
part(reg,"  func configurationError("),
part("ProviderModelSelection","struct ProviderModelChoice:","  func chooseChatModel("),
part("ProviderModelSelection","  func saveProviderModels(","struct ChatModelPicker:"),
part("ModelInventoryField","func fetchNativeModelInventory(","struct ModelInventoryField:"),
part("PlanAccountView","struct PlanAccountState:","final class PlanAccountStore:"),
part("DeepSeekAccountView","struct DeepSeekAccountState:","final class DeepSeekAccountStore:"),
"extension WorkspaceStore {",
(snapshot/"mac1-preferences.swift").read_text() if legacy else "\n".join([part(ws,"  private func restoreDesktopSettings()", "  private func startDesktopPolling()"),
"func legacyRestore(){restoreDesktopSettings()}",
"func legacySelect(){ let path=directory.path",
part(identity,"      let saved = self.decode(dc_read_macos_preferences", "      guard let registry"),
part(identity,"        self.profileID = saved?", "        self.defaultProfileID = saved?").strip(),
part(identity,"        self.defaultProfileID = saved?").splitlines()[0],
part(identity,"        self.theme = saved?","        self.settingsSection ="),
part(identity,"        self.showReasoning = saved?","        self.pluginPages"),
part(identity,"        self.contextPreferences = saved?","        self.busy = false"),"}",
part(ws,"  func saveSettings()","  func reload(refreshMessages:"),
]),
part(ws,"  func testConnection(profile:","  @discardableResult\n  func openChat("),
"}"]))
files=[p/(name+".swift") for name in ("ProviderConfigurationView","PublicModelPricing","ReferencePriceNumber","ModelReferencePricing","DeploymentConfirmationStore","DeploymentConfirmationView","ModelCapabilityRecord","ModelContextBudget","ModelDeploymentConfirmation","ModelSwitchView","ChatBudgetPreview","../Settings/GeneralPreferences","../App/NavigationControls")]
settings="../Settings/SettingsView"
editor=base/"PriceEditor.swift"
editor.write_text("\n".join(["import Foundation", """
@MainActor final class PriceEditor {
  let store:WorkspaceStore
  var draft:ModelProfile
  var credentialRead:UUID?, credentialSave:UUID?, referencePriceTask:Task<Void,Never>?
  var editorInstance=UUID(), referencePriceRequest=UUID(), referencePriceLoading=false, referencePriceIssue=""
  var referencePrice:ModelReferencePrice?
  init(_ s:WorkspaceStore,_ m:ModelProfile) { store=s;draft=m }
  func clearReferenceApplication() {}
  func scheduleBudgetPreview(immediate:Bool,keepMeasurement:Bool) {}
  func start() { refreshReferencePrice() }
""",part(settings,"  private var hasConfigurationLock:", "  var body: some View"),
part(settings,"  private var capabilityConnectionMatchesSaved:","  private var budgetPreviewKey:"),
part(settings,"  private var referenceRouteSupported:", "  private var referenceCostRecommendationSection:"),
part(settings,"  private func refreshReferencePrice()", "  private func applyReferenceAdvice()").replace("{ quote, issue in","{ [self] quote, issue in"),"}"]))
pricing=base/"Pricing.swift"
original=(p/"PublicModelPricing.swift").read_text()
assert original.count("try await session.bytes(for: request)")==1
pricing.write_text(original.replace("try await session.bytes(for: request)","try PricePeer.send(request)"))
files[files.index(p/"PublicModelPricing.swift")]=pricing
files.append(editor)
args=["swiftc","-parse-as-library","-swift-version","5","-whole-module-optimization","-Onone","-module-cache-path",base/"modules","-I",module,"-Iinclude","-Xcc","-iquoteinclude/dunlin",main,*files,here/"Host.swift",here/"Scenarios.swift",lib,"-o",base/"host"]
print("RUN",*args)
# 与工程保持相同的部署目标，避免宿主默认系统版本让离屏验收加载不同的 SwiftUI 宏。
settings = (a.parents[1] / "Configuration/Base.xcconfig").read_text().splitlines()
deployment, = [line.split("=", 1)[1].strip() for line in settings
               if line.partition("=")[0].strip() == "MACOSX_DEPLOYMENT_TARGET"]
compiler_env = dict(os.environ, MACOSX_DEPLOYMENT_TARGET=deployment,
                    SDKROOT=subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip())
print("MACOSX_DEPLOYMENT_TARGET", deployment, "SDKROOT", compiler_env["SDKROOT"])
subprocess.run(args,check=True,env=compiler_env)
for file in (main,base/"host",*files):
    print(hashlib.sha256(file.read_bytes()).hexdigest(),file)
