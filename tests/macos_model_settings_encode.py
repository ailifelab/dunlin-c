"""按声明边界抽取真实储存字段、配置保存方法与错误分支，不链接桌面服务。"""
from pathlib import Path
import os
import sys
import subprocess
from macos_language_support import SIMPLIFIED, language_bridge

def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]

def build(app, store, fixture, out):
    out.mkdir(parents=True, exist_ok=True)
    p = app / "Providers"
    models = (p/"Models.swift").read_text()
    pricing = (p/"PublicModelPricing.swift").read_text()
    reg = store.read_text()
    source = "\n".join([
        "import Foundation",
        (p/"ModelCapabilityRecord.swift").read_text(),
        part(pricing, "struct ModelReferencePrice:", "struct ReferencePriceObservation:"),
        part(pricing, "struct ContextAdviceApplication:", "enum ReferencePricingError"),
        part(models, "struct ModelProfile:", "  var effectiveOutputLimit:"),
        part(models, "  var contextBudget:", "  var knownInputLimit:"),
        part(models, "  mutating func resetConnectionCapabilities()", "  private var contextCapabilities:"), "}",
        (app/"Settings/GeneralPreferences.swift").read_text(),
        part(reg, "enum ProviderRetryPolicy:", "struct TurnCredentialRoute:"),
        part(reg, "struct ConfigRegistry:", "struct ConfigImportSource:"),
        "extension WorkspaceStore {",
        part(reg, "  var managingConfigurationAvailable:", "  func providerInUse("),
        part(reg, "  func acceptConfiguration(", "  func testProvider("),
        part(reg, "  func configurationError(", "  func previewConfiguration("),
        "}", fixture,
    ])
    assert not any(word in source for word in ("import AppKit", "import Security", "import SwiftUI",
                                               "import CDesktop", "URLSession", "modelCredential("))
    code = out/"Encode.swift"
    code.write_text(source)
    binary = out/"encode"
    subprocess.run(["swiftc", *language_bridge(out, env), "-parse-as-library", "-swift-version", "5", "-warnings-as-errors",
                    "-module-cache-path", out/"modules", code, "-o", binary], env=env, check=True)
    return binary


out = Path(sys.argv[1]).resolve()
for folder in ("home", "tmp", "modules"):
    (out / folder).mkdir(parents=True, exist_ok=True)
dev = Path(os.environ.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(out / "modules"),
           SWIFT_MODULECACHE_PATH=str(out / "modules"),
           SDKROOT=str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
           PATH=str(dev / "Toolchains/XcodeDefault.xctoolchain/usr/bin") + ":" + os.environ["PATH"])
root = Path(__file__).resolve().parents[1] / "dunlin-copilot/macos/Sources/DunlinApp"
fixture = Path(__file__).with_suffix(".swift").read_text()
binary = build(root, root / "Settings/ConfigRegistryStore.swift", fixture, out)
sys.exit(subprocess.run([binary, *SIMPLIFIED], cwd=out, env=env, timeout=45).returncode)
