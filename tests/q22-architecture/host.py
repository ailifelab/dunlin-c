"""编译同一外部调用方，分别链接正式静态核心和桌面测试动态库。"""
from pathlib import Path
import hashlib
import json
import shutil
from guard import sdk_inputs, text

HERE = Path(__file__).resolve().parent


def check(mac):
    flags = [*mac.flags, "-Wall", "-Wextra", "-Werror", "-pedantic", "-O1"]
    sanitize = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-fno-omit-frame-pointer"] if mac.sanitize else []
    flags.extend(sanitize)

    # 宿主不用仓库的完整 include 搜索路径，防止打包漏头由本地文件碰巧补足。
    stage = mac.work / "public"
    _, headers = sdk_inputs(mac.root, text(mac.root, "scripts/stage-agent-sdk.sh"))
    for name in headers:
        target = stage / Path(name).relative_to("include")
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(mac.root / name, target)
    shutil.copytree(mac.root / "include/dunlin/compact", stage / "dunlin/compact")
    source = "".join(f"#include <{h.relative_to(stage)}>\n" for h in sorted(stage.rglob("*.h"))
                     if h.name != "esp32.h")
    public = [stage if f == mac.root / "include" else f for f in flags]
    for compiler, lang, standard in ((mac.cc, "c", "c11"), (mac.cxx, "c++", "c++11")):
        mac.run([compiler, *public, "-x", lang, "-std=" + standard, "-fsyntax-only", "-"], source)
    print("SDK staged C11/C++11 header closure", source.count("#include"))

    def compile_unit(path, options=flags):
        out = mac.work / (path.name + ".o")
        compiler = [mac.cxx, "-std=c++11"] if path.suffix == ".cpp" else [mac.cc, "-std=c11"]
        mac.run([*compiler, *options, "-c", path, "-o", out])
        return out

    # 测试动态库并非完整通用 SDK。缺少包级探针时，单独链接正式探针，明确记录来源。
    sdk_probe = compile_unit(mac.root / "hosts/agent-sdk/capabilities.c")
    common = [compile_unit(HERE / "abi.c", public), compile_unit(HERE / "host.cpp", public)]
    components = [compile_unit(mac.root / "modules" / name) for name in (
        "model_credentials/credentials.c", "provider_catalog/selection.c",
        "agent_policy/policy.c", "agent_presentation/presentation.c")]
    def linked(kernel):
        return [sdk_probe, *components, mac.core / "libdunlin.a", kernel,
                mac.json, "-lcurl", "-framework", "Security", "-framework", "CoreFoundation"]

    static = linked(mac.core / "libdunlin-kernel.a")
    # 只补编轻量内核，不重建产品。单独执行原有分配失败、插件生命周期及固定轨迹断言。
    kernel = mac.root / "dunlin-compact/kernel/kernel.c"
    kernel_flags = ["-isysroot", mac.env["SDKROOT"], "-mmacosx-version-min=26.0",
                    "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", stage, *sanitize]
    current = compile_unit(kernel, kernel_flags)
    test = mac.work / "kernel-test"
    mac.run([mac.cc, *kernel_flags, "-std=c11", mac.root / "tests/kernel.c", current, "-o", test])
    unit = mac.run([test])
    mac.require("kernel unit tests passed" in unit.stdout, "KERNEL-C11")
    trace = mac.run([test, "--trace"], binary=True).stdout
    mac.require(trace == (mac.root / "tests/cordis/expected.trace").read_bytes(),
                "KERNEL-CORDIS", f"lines={len(trace.splitlines())} sha256={hashlib.sha256(trace).hexdigest()}")
    dynamic = [mac.sdk]
    if "dunlin_agent_sdk_check_v1" not in mac.symbols(mac.sdk):
        dynamic.insert(0, sdk_probe)
        print("DYNAMIC additional object hosts/agent-sdk/capabilities.c")
    outputs = []
    for mode, libraries in (("static", static), ("dynamic", dynamic), ("fresh-kernel", linked(current))):
        home = mac.work / mode
        home.mkdir()
        (home / "work").mkdir()
        base = dict(model="wire-alpha", base_url="https://fixture.invalid/v1", stream=False,
                    workspace="work", enabled_tools=[])
        profiles = dict(base, session_dir="sessions", active_model="alpha",
                        models=dict(alpha=dict(model="wire-alpha"), beta=dict(model="wire-beta", protocol="responses")))
        for path, config in (("profiles.json", profiles),
                             ("clock.json", dict(base, session_dir="separate")),
                             ("missing-port.json", dict(base, plugins=["loop"], session_dir="missing"))):
            (home / path).write_text(json.dumps(config))
        program = home / "host"
        mac.run([mac.cxx, "-mmacosx-version-min=26.0", "-isysroot", mac.env["SDKROOT"], *sanitize,
                 *common, *libraries, "-o", program])
        print("HOST", mode, "sanitized" if sanitize else "normal", hashlib.sha256(program.read_bytes()).hexdigest())
        run = mac.run([program], cwd=home, check=False)
        print(run.stdout.rstrip())
        if run.stderr:
            print(run.stderr[:1800].rstrip())
        passed = run.returncode == 0 and run.stdout.count("PASS ") == 4 and not any(
            marker in run.stderr for marker in ("Sanitizer", "runtime error"))
        mac.require(passed, "HOST-" + mode, f"exit={run.returncode}")
        if passed:
            outputs.append(run.stdout)
    mac.require(len(outputs) == 3 and len(set(outputs)) == 1, "HOST-SAME-RESULTS")
