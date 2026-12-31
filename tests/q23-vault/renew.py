"""只编译专属 Kimi 宿主，给生产账号适配器注入断网传输。mac2 可用相同入口。"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from hosts import audit, binpath, build, deps, fingerprint, here, out, root, run, tools
from swift import app, providers, assemble, section


def compile_host(window=False):
    base = assemble().read_text().split("@main struct Checks")[0]
    # 状态读取和实际刷新都走同一个 Kimi 专属边界。无任何真实网络兜底。
    source = base.replace("dc_plan_account_open(", "q23_plan(")
    assert "NSWorkspace." not in source
    label = "renew-panel" if window else "renew"
    if window:
        panel = section("PlanAccountView", "struct PlanAccountPanel:")
        marker = '.accessibilityIdentifier("plan.connection.renew." + kind)'
        assert panel.count(marker) == 1
        source += (here/"Renew.swift").read_text().split("@main struct Kimi")[0]
        source += panel.replace(marker, marker + ".buttonStyle(RenewButtonStyle())")
        source += (here/"RenewPanel.swift").read_text()
    else:
        source += (here/"Renew.swift").read_text()
    swift = out/(label+".swift")
    swift.write_text(source)
    files = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
             "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    for path in [providers/"PlanAccountView.swift", app/"Platform/CredentialAndCallbacks.swift",
                 app/"Settings/ConfigRegistryStore.swift", swift, *files, *[p for p in deps if isinstance(p, Path)]]:
        fingerprint(path)
    obj = build("renew-memory", here/"renew.c")
    adapter = build("renew-adapter", "modules/account_credentials/adapter.c", "dc_plan_account_open=q23_plan")
    imports = subprocess.check_output([tools/"nm", "-gu", adapter])
    assert b"_q23_plan" in imports and b"_dc_plan_account_open" not in imports
    binary = binpath/label
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"renew.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         swift, *files, obj, adapter, *deps, "-o", binary])
    audit(binary)


def execute(mode):
    binary = binpath/("renew-panel" if mode == "panel" else "renew")
    with tempfile.TemporaryDirectory(dir=out/"tmp", prefix="dl-accounts-renew-") as tmp:
        (Path(tmp)/"profiles").mkdir(mode=0o700)
        env = dict(os.environ, HOME=tmp, CFFIXED_USER_HOME=tmp, TMPDIR=tmp+"/",
                   XDG_CONFIG_HOME=tmp, XDG_CACHE_HOME=tmp, XDG_DATA_HOME=tmp, XDG_STATE_HOME=tmp)
        proc = subprocess.run([binary, mode], cwd=tmp, env=env, input=b"", capture_output=True, timeout=36)
        print("RUN", mode, "exit", proc.returncode, "binary", hashlib.sha256(binary.read_bytes()).hexdigest())
        assert all(mark not in proc.stdout for mark in (b"memory-refresh-", b"memory-old-", b"memory-renewed",
                                                        b"access_token", b"private-memory-error", b"plan-kimi-"))
        print(proc.stdout.decode(), end="", flush=True)
        if proc.stderr:
            print("stderr bytes", len(proc.stderr))
            for line in proc.stderr.splitlines():
                if b"Assertion failed" in line or b"Fatal error" in line:
                    print(line.split(b"file ")[-1][:180].decode(errors="replace"))
        for path in (Path(tmp)/"profiles").rglob("*"):
            if path.is_file():
                assert all(value not in path.read_bytes() for value in
                           (b"memory-refresh-", b"memory-old-", b"memory-renewed", b"private-memory-error"))
        return proc.returncode


if __name__ == "__main__":
    modes = sys.argv[1:]
    assert modes
    status = 0
    for mode in modes:
        if mode in ("build", "build-panel"):
            compile_host(mode == "build-panel")
        else:
            assert mode in ("current", "expired", "network", "rejected", "locked", "write", "unsaved",
                            "rotated", "switch", "stale", "unlock", "panel")
            if execute(mode):
                status = 1
    sys.exit(status)
