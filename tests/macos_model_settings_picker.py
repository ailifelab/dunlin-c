"""独立编译真实分组与选择逻辑。时间仅供对照，复杂度按键访问次数验收。"""
from pathlib import Path
import os
import subprocess
import sys
from macos_effort_bridge import effort_bridge
import textwrap

from macos_language_support import SIMPLIFIED, language_bridge, static_labels

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
providers = app / "Providers"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
for folder in ("home", "tmp", "modules"):
    (out / folder).mkdir(exist_ok=True)
dev = Path(os.environ.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(out / "modules"),
           SWIFT_MODULECACHE_PATH=str(out / "modules"),
           SDKROOT=str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
           PATH=str(dev / "Toolchains/XcodeDefault.xctoolchain/usr/bin") + ":" + os.environ["PATH"])


def part(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


source = (providers / "ProviderModelSelection.swift").read_text()
models = (providers / "Models.swift").read_text()
pricing = (providers / "PublicModelPricing.swift").read_text()
registry = (app / "Settings/ConfigRegistryStore.swift").read_text()
panel = source[source.index("private struct ChatModelPickerPanel:"):]
groups = part(source, "  var chatModelGroups:", "  func chooseChatModel(")
# 保留模型及服务商的全部存储字段，不引入无关的联网、预算和凭据操作。
defs = "\n".join([
    "import Foundation",
    (providers / "ModelCapabilityRecord.swift").read_text(),
    part(pricing, "struct ModelReferencePrice:", "struct ReferencePriceObservation:"),
    part(pricing, "struct ModelAppliedContextAdvice:", "enum ReferencePricingError"),
    part(models, "struct ModelProfile:", "  var effectiveOutputLimit:"),
    part(models, "  var contextBudget:", "  var knownInputLimit:") + "}",
    part(registry, "enum ProviderRetryPolicy:", "  var testIdentity:") + "}",
    part(source, "struct ChatModelGroup:", "extension WorkspaceStore"),
])
fixture = Path(__file__).with_suffix(".swift").read_text()
assert fixture.count("// 实际分组") == 2
apply_button = part(panel, 'Button(deferred ?', '.accessibilityIdentifier("model.quick.apply")')
for name, body in [
    ("渲染取值", part(panel, "    let groups = store.chatModelGroups", "VStack(alignment:")),
    ("初次展示", part(panel, "      let pending = deferred", "\n    }")),
    ("切换服务商", part(panel, "selected: item.id == groupID) {", "\n                }").split("{", 1)[1]),
    ("选择模型", part(panel, "  private func selectModel(", "  private func column")),
    ("点击应用", apply_button.split("{", 1)[1].split("}.buttonStyle(", 1)[0]),
    ("应用禁用条件", "let disabled = " + apply_button.split(".disabled(", 1)[1].strip()[:-1]),
    ("点击取消", part(panel, 'Button(appText("common.cancel")) {', '}.keyboardShortcut').split("{", 1)[1]),
]:
    assert fixture.count("// " + name) == 1
    fixture = fixture.replace("// " + name, textwrap.dedent(body).strip())
program = defs + "\n" + fixture.replace("// 实际分组", groups)
main = out / "main.swift"
main.write_text(program)
checks = [
    (panel.count("store.chatModelGroups") == 1, "同次面板渲染只有一个分组来源"),
    ("LazyVStack" in part(panel, "  private func column", "  private func choice")
     and all('column("' + title + '")' in static_labels(panel) for title in ["服务商", "模型"]),
     "服务商及模型长列均使用惰性布局"),
    (all(x in panel for x in ["ForEach(groups)", "ForEach(group?.models ?? [])", "selectModel(item)",
                              ".accessibilityAddTraits(selected ? .isSelected", "ForEach(efforts,"]),
     "两列完整参与选择，保留所选状态和思考档位"),
    (all(x in source for x in ['"model.switch"', '"model.quick.effort"', '"model.quick.apply"',
                              '.keyboardShortcut(.cancelAction)', 'Button(action:', 'SettingsLink',
                              'store.deferChatModel(', 'store.chooseChatModel(', 'store.usageReceipt(',
                              'store.identityEpoch', 'store.selectedChatChanges']),
     "保留键盘取消、辅助功能标识、额度、即时与下轮入口"),
]
for ok, message in checks:
    print("PASS" if ok else "FAIL", message, flush=True)
failed = not all(ok for ok, _ in checks)
timing = "--timing" in sys.argv
for flag in (["-O", "-Onone"] if timing else ["-Onone"]):
    binary = out / ("picker" + flag)
    print("swiftc", flag, flush=True)
    subprocess.run(["swiftc", *language_bridge(out), *effort_bridge(root, out, env), "-swift-version", "5", "-warnings-as-errors", "-module-cache-path",
                    out / "modules", flag, main, "-o", binary], env=env, check=True)
    run = subprocess.run([binary, *SIMPLIFIED] + (["--timing"] if timing else []), env=env)
    failed |= run.returncode != 0
sys.exit(int(failed))
