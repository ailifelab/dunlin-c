"""纯 Swift 交互夹具只链接两个无副作用的生产 C 接口，不引入桌面宿主。"""
import os
from pathlib import Path
import subprocess


def effort_bridge(root, out, env):
    header = out / "Efforts.h"
    declarations = []
    for name, signature in (("compact/protocol.h", "unsigned dunlin_reasoning_capability("),
                            ("desktop.h", "int dc_model_effort_available(")):
        lines = (root / "include/dunlin" / name).read_text().splitlines()
        declaration, = (line for line in lines if line.startswith(signature))
        declarations.append(declaration)
    header.write_text("\n".join(declarations) + "\n")
    prefix = Path(os.environ.get("HOMEBREW_PREFIX", "/opt/homebrew"))
    args = ["-import-objc-header", header, "-Xlinker", "-dead_strip"]
    for path in ("modules/providers/registry.c", "dunlin-compact/plugins/model/protocol.c"):
        obj = out / (Path(path).stem + ".o")
        subprocess.run(["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Os", "-ffunction-sections",
                        "-I", root/"include", "-I", prefix/"opt/json-c/include",
                        "-c", root/path, "-o", obj], env=env, check=True)
        args.append(obj)
    return args
