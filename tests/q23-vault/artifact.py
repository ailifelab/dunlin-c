"""在独立进程运行同一套 Kimi 断网断言，直接链接原包或 SDK3。"""
import os
from pathlib import Path
import subprocess
import sys

from hosts import audit, binpath, fingerprint, here, out, root, run, tools
from swift import app, providers
from verify_mac2 import debug, sdk, verify
import renew


def compile_swift(panel):
    name = "renew-panel" if panel else "renew"
    source = out/("fix-"+name+".swift")
    files = [providers/(name+".swift") for name in ("ModelDeploymentConfirmation", "ModelCapabilityRecord",
              "ModelContextBudget", "PublicModelPricing", "ReferencePriceNumber")]
    fingerprint(source)
    obj = out/("artifact-"+name+".o")
    run([tools/"swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", out/"swift",
         "-import-objc-header", here/"fix.h", "-I", app.parent/"CDesktop", "-I", root/"include",
         "-whole-module-optimization", "-c", source, *files, "-o", obj])
    fingerprint(obj)


def link(target, panel):
    path = {"mac2":debug, "sdk3":sdk}[target]
    name = "renew-panel" if panel else "renew"
    directory = binpath/target
    directory.mkdir(exist_ok=True)
    binary = directory/name
    # 不链接静态库，单独提供注入 HTTP 和拦截模型凭据的两个测试对象。
    objects = [out/("artifact-"+name+".o"), out/"fix-memory.o", out/"fix-adapter.o"]
    for obj in objects:
        fingerprint(obj)
    run([tools/"swiftc", *objects, path, "-Xlinker", "-rpath", "-Xlinker", path.parent, "-o", binary])
    audit(binary)
    libs = subprocess.check_output([tools/"otool", "-L", binary], text=True)
    assert str(path if target=="sdk3" else "@rpath/"+path.name)+" (" in libs
    assert (sdk.name if target=="mac2" else debug.name) not in libs
    symbols = subprocess.check_output([tools/"nm", "-m", binary], text=True).splitlines()
    for name in ("dc_plan_account_open","dc_plan_account_request","dc_identity_credential_check",
                 "dc_workspace_request","dc_identity_open","dc_bind_identity"):
        if panel and name=="dc_identity_credential_check":
            continue
        item, = [s for s in symbols if " _"+name+" " in s]
        print(item)
        assert "(undefined)" in item and path.stem in item
    print("PASS direct dynamic imports", target, path)


if __name__=="__main__":
    target, action, *cases = sys.argv[1:]
    assert target in ("mac2","sdk3") and action in ("build", "link", "run")
    assert cases and ("panel" not in cases or cases==["panel"])
    verify()
    if action=="build":
        compile_swift(cases==["panel"])
    if action!="run":
        link(target,cases==["panel"])
    renew.binpath = binpath/target
    exits = [renew.execute(case) for case in cases]
    assert not any(exits), [case for case, code in zip(cases,exits) if code]
    print("PASS",target,len(cases),"individual processes, Kimi only")
