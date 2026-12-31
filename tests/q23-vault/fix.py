"""只编译专属账号对象和本组 Swift 宿主，复用原有断言。"""
import os
from pathlib import Path
import re
import subprocess
import sys

from hosts import audit, binpath, build, deps, fingerprint, here, out, root, run, tools
from swift import app, providers, assemble, section
from renew import execute


def compile_local(window):
    label = "renew-panel" if window else "renew"
    source = assemble().read_text().split("@main struct Checks")[0].replace("dc_plan_account_open(", "q23_plan(")
    assert "NSWorkspace." not in source and "renewing: true" in source and '"op":"renew"' in source
    original = (here/"Renew.swift").read_text()
    if window:
        panel = section("PlanAccountView", "struct PlanAccountPanel:")
        marker = '.accessibilityIdentifier("plan.connection.renew." + kind)'
        assert panel.count(marker) == 1
        source += original.split("@main struct Kimi")[0]
        source += panel.replace(marker, marker + ".buttonStyle(RenewButtonStyle())")
        source += (here/"RenewPanel.swift").read_text()
    else:
        line = "    let mode = CommandLine.arguments[1]"
        assert original.count(line) == 1
        source += original.replace(line, line+'\n    if mode.hasPrefix("extra-") { extraCase(mode); return }')
        source += (here/"Fix.swift").read_text()
    file = out/("fix-"+label+".swift")
    file.write_text(source)
    docs = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
            "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    for path in [providers/"PlanAccountView.swift", app/"Platform/CredentialAndCallbacks.swift",
                 app/"Settings/ConfigRegistryStore.swift", file, *docs, *[p for p in deps if isinstance(p, Path)]]:
        fingerprint(path)
    plan = build("fix-plan", "modules/plan_account/account.c", "curl_easy_perform=fix_network_forbidden")
    adapter = build("fix-adapter", "modules/account_credentials/adapter.c", "dc_plan_account_open=q23_plan",
                    "dc_model_credential_resolve=fix_model_forbidden")
    memory = build("fix-memory", here/"fix.c")
    for obj, expected in [(plan,b"_fix_network_forbidden"),(adapter,b"_fix_model_forbidden")]:
        imports = subprocess.check_output([tools/"nm", "-gu", obj])
        assert expected in imports and b"_curl_easy_perform" not in imports and b"_dc_model_credential_resolve" not in imports
        fingerprint(obj)
    binary = binpath/label
    link_map = out/("fix-"+label+".map")
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"fix.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         file, *docs, memory, adapter, plan, *deps, "-Xlinker", "-map", "-Xlinker", link_map, "-o", binary])
    audit(binary)
    lines = link_map.read_text(encoding="latin-1").splitlines()
    item = next(s for s in lines if s.endswith("/fix-plan.o") and s.startswith("["))
    source_index = int(re.search(r"\[\s*(\d+)\]",item).group(1))
    matched = [s for s in lines if s.endswith(" _dc_plan_account_request") or s.endswith("\t_dc_plan_account_request")]
    assert len(matched) == 1 and int(re.search(r"\[\s*(\d+)\]",matched[0]).group(1)) == source_index
    print("PASS local plan object verified", item, matched[0])
    print("PASS abort on live network, browser, model credential resolver or non-Kimi account")


if __name__ == "__main__":
    result = 0
    for name in sys.argv[1:]:
        if name in ("build", "build-panel"):
            compile_local(name == "build-panel")
        else:
            assert name in ("current","expired","network","rejected","write","unlock","unsaved",
                            "rotated","switch","stale","panel") or name.startswith("extra-")
            if execute(name):
                result = 1
    sys.exit(result)
