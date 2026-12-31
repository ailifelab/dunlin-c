"""编译实际账号目录、状态文案和分页控件。仅使用内存凭据及 C 传输回调。"""
from pathlib import Path
import os
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
assert sys.platform == "darwin" and __debug__
out = root / ".tmp/q22-models"
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
p = app / "Providers"
dev = Path("/Applications/Xcode.app/Contents/Developer")
tool = dev / "Toolchains/XcodeDefault.xctoolchain/usr/bin"
for folder in ("home", "tmp", "modules", "account"):
    (out / folder).mkdir(mode=0o700, parents=True, exist_ok=True)
env = dict(HOME=str(out/"home"), CFFIXED_USER_HOME=str(out/"home"), TMPDIR=str(out/"tmp") + "/",
           PATH=str(tool) + ":/usr/bin:/bin", CLANG_MODULE_CACHE_PATH=str(out/"modules"),
           SDKROOT=str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"))


def part(file, start, stop):
    text = (p / (file + ".swift")).read_text()
    i = text.index(start)
    return text[i:text.index(stop, i)]


source = "\n".join([
    "import SwiftUI\nimport CDesktop",
    part("ProviderModelSelection", "struct ProviderModelChoice:", "struct ChatModelGroup:"),
    part("../Settings/ConfigRegistryStore", "enum ModelConnectionFeedback", "struct ConfigImportSource:"),
    part("DeepSeekAccountView", "struct DeepSeekAccountState:", "struct DeepSeekAccountModel:"),
    part("PlanAccountView", "struct PlanAccountState:", "final class PlanAccountStore:"),
    "enum PlanAccountStore {", part("PlanAccountView", "  static func message(", "\n}"), "}",
    "enum SettingsValidation {", part("ProviderConfigurationView", "  static func accountIssue(", "  static func belongs("), "}",
    part("ModelInventoryField", "func fetchNativeModelInventory(", '  if profile.authentication == "deepseek-account"'),
    '  preconditionFailure("仅测套餐路径")\n}',
    part("ProviderConfigurationView", "struct ModelListPage<Row>", "extension ModelListPage"),
    part("ProviderConfigurationView", "struct ModelPageControls", "struct ModelListSearch"),
    (root / "tests/q22-models/Accounts.swift").read_text()
])
def run(name, text, files=()):
    file = out / (name + ".swift")
    file.write_text(text)
    exe = out / (name + "-test")
    subprocess.run([tool/"swiftc", "-swift-version", "5", "-warnings-as-errors", "-parse-as-library",
                    "-module-cache-path", out/"modules", "-I", app.parent/"CDesktop", "-I", root/"include",
                    file, *files, (Path(sys.argv[1]).resolve() if len(sys.argv)>1 else root/"build/q21-fx11/libdunlin-test.dylib"), "-o", exe], cwd=out, env=env, check=True)
    subprocess.run([exe], env=env, cwd=out/"account", timeout=25, check=True)


run("Accounts", source)
view = "../Settings/SettingsView"
window = (root/"tests/q22-models/Window.swift").read_text()
for label, body in (
    ("保存键", part(view, "  private var savedKey:", "  private var automaticCheckID:")),
    ("打开目录", part("ProviderConfigurationView", "  private func openRequestedCatalog()", "  private func ownerName(")),
    ("跳转按钮", part(view, "        guard savedConnection?.id == saved.id, savedKey == key, modelCatalog.canOpenDirectory(key)",
                    "      }, retry:")),
):
    assert window.count("// " + label) == 1
    window = window.replace("// " + label, body)
declarations = "\n".join([
    "import Combine",
    part("Models", "struct ModelProfile:", "struct ContextPreferences:"),
    part("../Settings/ConfigRegistryStore", "enum ProviderRetryPolicy:", "struct TurnCredentialRoute:"),
    part("../Settings/ConfigRegistryStore", "struct ProviderTestIdentity:", "struct ProviderConnectionTest:"),
    part("../Settings/ConfigRegistryStore", "enum ModelConnectionFeedback", "struct ConfigImportSource:"),
    part("ProviderModelSelection", "struct ProviderModelChoice:", "extension WorkspaceStore"),
    part("ModelInventoryField", "extension ModelProfile {", "struct ModelInventoryField:"),
    part("ProviderConfigurationView", "struct ModelParameterPatch", "struct CredentialDestinationConfirmation"),
])
run("Window", window + "\n" + declarations, [p/(name + ".swift") for name in (
    "ModelDeploymentConfirmation", "ModelCapabilityRecord", "ModelContextBudget", "PublicModelPricing",
    "ReferencePriceNumber", "PlanAccountView", "DeepSeekAccountView")])
