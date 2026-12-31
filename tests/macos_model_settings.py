"""离屏运行设置页的生产提交代码，隔离存储边界，不启动 App 或读取钥匙串。"""
import os
from pathlib import Path
import subprocess
import sys

from macos_language_support import SIMPLIFIED, language_bridge

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
providers = app / "Providers"
settings = app / "Settings"
config = (providers / "ProviderConfigurationView.swift").read_text()
selection = (providers / "ProviderModelSelection.swift").read_text()
model = (settings / "SettingsView.swift").read_text()
provider = (providers / "ProviderSettingsView.swift").read_text()
registry = (settings / "ConfigRegistryStore.swift").read_text()
forms = (providers / "ModelInventoryField.swift").read_text()

# 确认实际控件使用下方回放的入口，避免只测试一个已脱离界面的辅助方法。
for editor in (model, provider):
    assert "set: editSecret" in editor and "CredentialInputNotice(discard: loadSecret)" in editor
    assert "requestAllowed: inventoryRequestAllowed" in editor
assert "guard isEnabled, !loading, requestAllowed(secret)" in forms
assert "if let issue = draft.outputLimitIssue" in model and '"model.outputBudget.issue"' in model


def between(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start)]


# 直接编译产品数据类型、提交分支和参数补丁。替身只记录送到持久化边界的内容。
source = "\n".join([
    "import Foundation\nimport CDesktop\nimport Combine",
    between((providers / "Models.swift").read_text(), "struct ModelProfile:", "struct ContextPreferences:"),
    between(registry, "enum ProviderRetryPolicy:", "struct TurnCredentialRoute:"),
    between(registry, "struct ProviderTestIdentity:", "struct ProviderConnectionTest:"),
    between(registry, "enum ModelConnectionFeedback", "struct ConfigImportSource:"),
    between(selection, "struct ProviderModelChoice:", "extension WorkspaceStore"),
    between(forms, "extension ModelProfile {", "struct SavedConnectionView:"),
    between(config, "struct ModelParameterPatch", "struct CredentialDestinationConfirmation"),
])
fixture = (root / "tests/macos_model_settings.swift").read_text()
for name, body in [
    ("EDITOR_TYPE", between(model, "  private struct Editor: Identifiable", "  @State private var editor:")),
    ("EDITOR_CLOSE", between(model, "  private func closeEditor(", "  private func requestNavigation(")),
    ("EDITOR_SAVED", between(model, "        onSaved: { saved in\n", "\n        }, onClose:").split("\n", 1)[1]),
    ("MODEL_RECEIVE", between(model, "    .onChange(of: store.profiles) { old, models in\n", "\n    }\n  }\n  private var savedDeploymentProfile").split("\n", 1)[1]),
    ("MODEL_AUTH_CHANGE", between(model, ".onChange(of: credentialTarget)", "\n").split(" in ", 1)[1].rsplit(" }", 1)[0]),
    ("PROVIDER_AUTH_CHANGE", between(provider, ".onChange(of: credentialTarget)", "\n").split(" in ", 1)[1].rsplit(" }", 1)[0]),
    ("MODEL_LOAD", between(model, "  private func loadSecret()", "  private func readExistingSecret(")),
    ("PROVIDER_LOAD", between(provider, "  private func loadSecret()", "  private func readExistingSecret(")),
    ("MODEL_SECRET", between(model, "  private var secretChanged:", "  private var hasConfigurationLock:")),
    ("MODEL_SAVE", between(model, "  private func save(allowInteraction:", "  private func referenceApplicationSaveIssue(")),
    ("PROVIDER_SECRET", between(provider, "  private var secretChanged:", "  private var visibleTest:")),
    ("PROVIDER_TEST", between(provider, "  private func test()", "  private func loadSecret()")),
    ("PROVIDER_GUARD", between(provider, "  private func canSendCurrentCredential()", "  private func field<Content")),
    ("PROVIDER_SAVE", between(provider, "  private func save(allowInteraction:", "  private func credentialSaveMessage(")),
    ("MODEL_COMMIT", between(model, "  private func commit(_ profile:", "  private func discardStagedCredential(")),
    ("PROVIDER_COMMIT", between(provider, "  private func commit(_ provider:", "  private func discardStagedCredential(")),
]:
    assert fixture.count("// " + name) == 1
    fixture = fixture.replace("// " + name, body)

(out / "Declarations.swift").write_text(source)
(out / "Checks.swift").write_text(fixture)
objects = []
prefix = Path(os.environ.get("HOMEBREW_PREFIX", "/opt/homebrew"))
sanitize = os.environ.get("QA20_ASAN") == "1"
for path in ["modules/context/budget.c", "modules/providers/registry.c", "dunlin-compact/plugins/model/model.c", "dunlin-compact/plugins/model/protocol.c"]:
    obj = out / (Path(path).stem + ".o")
    objects.append(str(obj))
    cc = ["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Os", "-ffunction-sections",
          "-I", str(root / "include"), "-I", str(prefix / "opt/json-c/include"),
          "-c", str(root / path), "-o", str(obj)]
    if sanitize:
        cc.append("-fsanitize=address")
    subprocess.run(cc, check=True)
compile_cmd = [
    "xcrun", "swiftc", *language_bridge(out), "-parse-as-library", "-swift-version", "5", "-warnings-as-errors",
    "-I", str(app.parent / "CDesktop"), "-I", str(root / "include"), "-module-cache-path", str(out / "modules"),
    str(out / "Declarations.swift"), *objects, "-Xlinker", "-dead_strip",
    *(str(providers / (name + ".swift")) for name in (
        "ModelDeploymentConfirmation", "ModelCapabilityRecord", "ModelContextBudget",
        "PublicModelPricing", "ReferencePriceNumber")),
]
if sanitize:
    compile_cmd += ["-sanitize=address"]
for check in (root / "tests/model_parameter_patch.swift", out / "Checks.swift"):
    executable = out / check.stem
    subprocess.run(compile_cmd + [str(check), "-o", str(executable)], check=True)
    subprocess.run([str(executable), *SIMPLIFIED], check=True)

if "--loopback" in sys.argv[2:]:
    import json
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from threading import Thread

    # 复用生产目录请求和响应映射，所有对外请求只指向本测试监听的动态端口。
    inventory = out / "Inventory.swift"
    account = (providers / "DeepSeekAccountView.swift").read_text()
    inventory.write_text("import Foundation\nimport CDesktop\n"
                         + between(account, "struct DeepSeekAccountState:", "final class DeepSeekAccountStore:")
                         + between((providers / "PlanAccountView.swift").read_text(),
                                   "struct PlanAccountState:", "final class PlanAccountStore:")
                         + between(forms, "func fetchNativeModelInventory(", "extension ModelProfile {"))
    objects = []
    for index, path in enumerate(["modules/providers/discovery.c", "dunlin-compact/runtime/json.c",
                                  "modules/deepseek_account/account.c", "modules/plan_account/account.c",
                                  "modules/content/hash.c", "desktop/desktop.c", "dunlin-compact/plugins/model/protocol.c"]):
        obj = out / ("inventory-" + str(index) + ".o")
        objects.append(str(obj))
        cc = ["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Os", "-ffunction-sections",
              "-I", str(root / "include"), "-I", str(prefix / "opt/json-c/include"),
              "-I", str(prefix / "opt/openssl@3/include"), "-c", str(root / path), "-o", str(obj)]
        if sanitize:
            cc.append("-fsanitize=address")
        subprocess.run(cc, check=True)
    probe = (root / "tests/macos_model_inventory_probe.swift").read_text()
    for name, body in [
        ("SAVE_CHOICES", between(selection, "  func saveProviderModels(", "\n}\nstruct ProviderModelSelection:")),
        ("WINDOW_CHECK", between(model, "  private var savedKey:", "  private var contentTitle:")),
        ("WINDOW_OPEN", between(config, "  private func openRequestedCatalog()", "  private func ownerName(")),
        ("PICKER_ROWS", between(selection, "  private var key: SettingsModelCatalog.Key", "  var body: some View")),
        ("EDITOR_CHOICES", between(forms, "  private var key: SettingsModelCatalog.Key?", "  private var loading: Bool")),
    ]:
        assert probe.count("// " + name) == 1
        probe = probe.replace("// " + name, body)
    (out / "Probe.swift").write_text(probe)
    binary = out / "inventory"
    subprocess.run(compile_cmd + [str(inventory), str(out / "Probe.swift"),
                                  *objects, "-lcurl", "-L", str(prefix / "opt/json-c/lib"), "-ljson-c",
                                  "-L", str(prefix / "opt/openssl@3/lib"), "-lcrypto", "-o", str(binary)], check=True)

    class Peer(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.server.paths.append("unexpected POST")
            self.send_error(405)

        def do_GET(self):
            self.server.paths.append(self.path)
            branch = self.path.split("/")[1]
            expected = {"anonymous": None, "replace": "Bearer synthetic-replacement"}.get(
                branch, "Bearer synthetic-inventory-value")
            if self.headers.get("Authorization") != expected:
                self.send_error(401)
                return
            status = int(branch) if branch.isdigit() else 200
            body = {"data": []}
            if self.path == "/v1/models":
                body = {"data": [{"id": "remote-a"}], "has_more": True, "last_id": "remote-a"}
            elif self.path == "/v1/models?after=remote-a":
                body = {"data": [{"id": "remote-a"}, {"id": "remote-b"}]}
            elif branch == "window":
                body = {"data": [{"id": "model-%02d" % i} for i in range(1, 24)]}
            elif branch in {"anonymous", "replace"}:
                body = {"data": [{"id": "no-auth" if branch == "anonymous" else "replacement"}]}
            elif branch == "invalid":
                body = {"unrecognized": []}
            data = json.dumps(body).encode()
            self.send_response(status)
            if status == 302:
                self.send_header("Location", "/unexpected")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
        server.paths = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            env = {**os.environ, "NO_PROXY": "127.0.0.1", "no_proxy": "127.0.0.1"}
            subprocess.run([str(binary), str(out), str(server.server_port)], env=env, timeout=45, check=True)
            assert server.paths == ["/v1/models", "/v1/models?after=remote-a"] * 2 + [
                "/" + name + "/models" for name in ("401", "402", "403", "404", "429", "503", "504",
                                                     "302", "empty", "invalid", "anonymous", "replace")
            ], server.paths
            print("PASS 16 次预期 GET，零 POST、零重定向跟随、零额外请求")
            before = len(server.paths)
            subprocess.run([str(binary), str(out), str(server.server_port), "--reuse-only"],
                           env=env, timeout=45, check=True)
            assert server.paths[before:] == ["/window/models"], server.paths[before:]
            print("PASS 设置窗口 23 个模型只发一次目录 GET，零 POST、零重复请求")
        finally:
            server.shutdown()
            thread.join()
