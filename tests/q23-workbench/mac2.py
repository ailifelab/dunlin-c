"""mac2 独立离屏宿主。直接使用原包调试库，保留 sdk3 作为另一组对照。"""
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

t = Path(__file__).resolve().parent
q = t/".scratch"
repo = t.parents[1]
lead = repo/"reports/q23/lead"
assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
contents = assets.parents[1]
cmd = contents/"MacOS/dunlin"
debug = contents/"MacOS/Dunlin Copilot.debug.dylib"
sdk = repo/"build/q23-c/libdunlin-test.dylib"
swiftc = Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
target = q/"workbench-debug"
assert sys.platform == "darwin" and Path(os.environ["HOME"]).is_relative_to(q)
assert Path(os.environ["TMPDIR"]) == q/"tmp" and not q.is_symlink()
assert os.environ["https_proxy"] == "http://127.0.0.1:1" and contents.parent.suffix == ".app"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def check():
    checks = []
    for filename, parent in (("mac2.ready",contents),("sdk3.ready",repo)):
        raw = (lead/filename).read_text()
        for h, item in re.findall(r"^([a-f0-9]{64})  (.*)$",raw,re.M):
            path = parent/item
            assert digest(path) == h, path
            checks.append(path)
            print("PIN",h,item)
    assert all(f in checks for f in (cmd,debug,sdk))
    before, after = [json.loads((lead/("mac2-"+phase+".json")).read_bytes()) for phase in ("before","after")]
    files = [repo/x for x in ("desktop/extension_switches.inc","dunlin-command/src/desktop_plugins.inc",
                               "desktop/extensions.c","dunlin-command/src/desktop_providers.c")]
    for x in sorted((repo/"dunlin-copilot/macos/Sources/DunlinApp/Extensions").glob("*.swift")):
        files.append(x)
    files.append(repo/"dunlin-copilot/macos/Sources/DunlinApp/Providers/DiscoveryView.swift")
    for path in files:
        key = str(path.relative_to(repo))
        assert digest(path) == before[key] == after[key], key
        print("SOURCE",digest(path),key)
    print("PASS",len(files),"mac2 inputs",flush=True)


def build(src=None):
    # 只使用 build.py 生成的组合源。测试进程通过 rpath 加载原包内库，不移动应用和命令。
    src = src or q/"Offscreen.swift"
    assert src.is_file() and not target.exists() and not target.is_symlink()
    args = [str(swiftc),"-parse-as-library","-swift-version","5","-Onone","-target","arm64-apple-macosx26.0",
            "-module-cache-path",str(q/"modules"),"-sdk",os.environ["SDKROOT"],
            "-I",str(repo/"dunlin-copilot/macos/Sources/CDesktop"),"-Xcc","-I"+str(repo/"include"),
            str(src),str(debug),"-Xlinker","-rpath","-Xlinker",str(debug.parent),"-o",str(target)]
    print("compiledSource",digest(src),shlex.join(args),flush=True)
    subprocess.run(args,cwd=q,check=True)
    linking = subprocess.check_output([str(swiftc.parent/"otool"),"-L",str(target)],text=True)
    assert "@rpath/Dunlin Copilot.debug.dylib " in linking and "libdunlin-test" not in linking
    print("PASS",digest(target),next(x for x in linking.splitlines() if "Copilot.debug" in x))


def run(names):
    assert names and target.is_file()
    sys.argv = [str(t/"exercise.py"),str(cmd),str(debug),*names]
    sys.path.insert(0,str(t))
    import exercise
    exercise.exe = target
    if "native_recovery" in names:
        from mac2_boundaries import native_recovery
        exercise.native_recovery = native_recovery
    exercise.main()


if __name__=="__main__":
    check()
    if sys.argv[1:] == ["build"]:
        build()
    elif sys.argv[1:] != ["pin"]:
        run(sys.argv[1:])
