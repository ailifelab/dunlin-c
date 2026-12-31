"""离屏复现思考强度回调与目录淘汰。提取真实选择、预览编码、调度和页头显示逻辑。"""
import os
from pathlib import Path
import subprocess
import sys
from macos_effort_bridge import effort_bridge

from macos_language_support import SIMPLIFIED, language_bridge

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
out = Path(sys.argv[1]).resolve()
for folder in ("home", "tmp", "modules"):
    (out / folder).mkdir(parents=True, exist_ok=True)
dev = Path(os.environ.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(out / "modules"),
           SWIFT_MODULECACHE_PATH=str(out / "modules"),
           SDKROOT=str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
           PATH=str(dev / "Toolchains/XcodeDefault.xctoolchain/usr/bin") + ":" + os.environ["PATH"])


def part(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


p = app / "Providers"
picker = (p / "ProviderModelSelection.swift").read_text()
switch = (p / "ModelSwitchView.swift").read_text()
models = (p / "Models.swift").read_text()
prices = (p / "PublicModelPricing.swift").read_text()
inventory = (p / "ModelInventoryField.swift").read_text()
settings = (app / "Settings/SettingsView.swift").read_text()
registry = (app / "Settings/ConfigRegistryStore.swift").read_text()
config = (p / "ProviderConfigurationView.swift").read_text()
route = (p / "ModelDeploymentConfirmation.swift").read_text()
header = part(inventory, "struct SavedConnectionView:", "struct ModelInventoryField:")
call = part(settings, "SavedConnectionView(saved:", "\n    }")
definitions = "\n".join([
    "import Foundation\nimport Combine",
    (p / "ModelCapabilityRecord.swift").read_text(),
    part(prices, "struct ModelReferencePrice:", "struct ReferencePriceObservation:"),
    part(prices, "struct ModelAppliedContextAdvice:", "enum ReferencePricingError"),
    part(models, "struct ModelProfile:", "  var effectiveOutputLimit:"),
    part(models, "  var contextBudget:", "  var knownInputLimit:"),
    part(models, "  mutating func resetConnectionCapabilities()", "  private var contextCapabilities:"),
    part(route, "  func hasSameDeploymentRoute(", "\n}"), "}",
    part(registry, "enum ProviderRetryPolicy:", "struct TurnCredentialRoute:"),
    part(registry, "struct ProviderTestIdentity:", "struct ProviderConnectionTest:"),
    part(registry, "enum ModelConnectionFeedback", "struct ConfigImportSource:"),
    "enum SettingsValidation {", part(config, "  static func belongs(", "  static func providerIssue("), "}",
    part(picker, "struct ProviderModelChoice:", "extension WorkspaceStore"),
    part(inventory, "struct SavedConnection:", "struct SavedConnectionView:"),
])

fixture = Path(__file__).with_suffix(".swift").read_text()
for name, body in [
    ("选择回调", part(picker, "  func chooseChatModel(", "  func saveProviderModels(")),
    ("预览请求", part(switch, "  func previewModelSwitch(", "    queue.async {")),
    ("窗口调度", part(settings, "  private var savedKey:", "  private var contentTitle:")),
    ("构造提示", call.replace("SavedConnectionView(", "SavedConnectionView(store: store, catalog: modelCatalog, ")),
    ("提示状态", part(header, "  let saved: SavedConnection", "  var body: some View")),
    ("提示取值", part(header, "    let result = result", "    HStack(")),
    ("提示文本", part(header, "Text(result?.message", "\n").strip()[5:-1]),
    ("重试条件", part(header, "if let result, !result.success", " {")),
    ("重试禁用", part(header, 'Button(appText("model_inventory_field.retest_a13550662"), action: retry).disabled(', "\n").split(".disabled(")[1][:-1]),
]:
    assert fixture.count("// " + name) == 1, name
    fixture = fixture.replace("// " + name, body)

program = definitions + "\n" + fixture
assert all(token not in program for token in ["import AppKit", "import SwiftUI", "import Security",
                                               "import CDesktop", "URLSession", "dc_workspace_request"])
source, binary = out / "Followup.swift", out / "followup"
source.write_text(program)
subprocess.run(["swiftc", *language_bridge(out), *effort_bridge(root, out, env), "-parse-as-library", "-swift-version", "5", "-warnings-as-errors",
                "-module-cache-path", out / "modules", source, "-o", binary], env=env, check=True)
sys.exit(subprocess.run([binary, *SIMPLIFIED], env=env, cwd=out).returncode)
