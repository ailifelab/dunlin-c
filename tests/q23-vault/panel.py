"""本进程离屏 SwiftUI 宿主。没有窗口前置、系统辅助功能授权、浏览器或系统密钥库。"""
from pathlib import Path
import subprocess
import tempfile

from accounts import Case, safe
from hosts import audit, binpath, build, deps, fingerprint, here, out, root, run, tools
from swift import app, providers, assemble, section


def compile_panel():
    files = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
             "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    source = assemble().read_text().split("@main struct Checks")[0]
    source += section("PlanAccountView", "struct PlanAccountPanel:")
    source += section("DeepSeekAccountView", "struct DeepSeekAccountPanel:")
    source += (here/"Panel.swift").read_text()
    assert "NSWorkspace" not in source and "AccountAuthorizationSessions(" not in source
    swift = out/"Panel.swift"
    swift.write_text(source)
    fingerprint(swift)
    binary = binpath/"panel"
    module = build("control", here/"panel.m")
    memory = out/"memory.o"
    fingerprint(memory)
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"panel.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         swift, *files, memory, module, *deps, "-o", binary])
    audit(binary)


def panel(kind):
    assert kind in ("kimi", "deepseek")
    with tempfile.TemporaryDirectory(prefix="dl-accounts-") as tmp:
        case = Case(Path(tmp))
        case.seed(kind)
        proc = subprocess.run([binpath/"panel", kind], cwd=case.base, env=case.env, input=b"",
                              capture_output=True, timeout=30)
        safe(proc.stdout)
        print(proc.stdout.decode(), end="")
        print(kind, "exit", proc.returncode, "events", case.events())
        if proc.stderr:
            safe(proc.stderr)
            print(proc.stderr.decode(errors="replace")[:280])
        assert proc.returncode == 0
        assert case.events().replace("r", "") == ("odl" if kind == "deepseek" else "d")
        status = case.plain("account-status", kind)
        assert status["configured"] and status["revision"] == 1 and not status["linkedModels"]
        assert not case.available(kind)["signedIn"]
        print("PASS", kind, "bundle reads committed provider, isolated login absent after GUI sign-out")


if __name__ == "__main__":
    import os
    if os.environ.get("Q23_COMPILE"):
        compile_panel()
    else:
        for account in ("kimi", "deepseek"):
            panel(account)
