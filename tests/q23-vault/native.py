"""在正式适配器下方替换 Security 和传输，用同一组对象连接命令与 Swift。"""
import subprocess
from hosts import (audit, binpath, build, debug, deps, executable, fingerprint, here, main, out, root, run, src, tools)
from swift import app, assemble, providers


def native():
    vault = build("native", "modules/native_vault_macos/vault.c",
                  "dc_macos_vault_copy_access_group=unused_access", "dc_macos_vault_copy_application_group=unused_application",
                  "SecItemCopyMatching=q23_copy", "SecItemUpdate=q23_update",
                  "SecItemAdd=q23_add", "SecItemDelete=q23_delete")
    items = [build(name, here/(name+".c")) for name in ("slots", "memory", "usage", "transport")]
    shared = items+[vault]
    for obj in shared:
        symbols = subprocess.check_output([tools/"nm", "-gu", obj])
        assert not any(s in symbols for s in (b"SecItem", b"SecKeychain", b"curl_easy_perform", b"dunlin_curl_post_observed_v2"))
    owner, command = [debug/src/(name+".o") for name in ("desktop_owner_macos", "desktop_providers")]
    for obj in main+[owner, command]+[path for path in deps if not isinstance(path, str)]:
        fingerprint(obj)
    executable("command", main+[owner, command]+shared, browser=False)
    return shared


def logic(shared):
    files = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
             "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    binary = binpath/"native"
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"bridge.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         assemble(native=True), *files, *shared, *deps, "-o", binary])
    audit(binary)


if __name__ == "__main__":
    logic(native())
