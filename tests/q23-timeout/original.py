"""按原入口分别运行两个摘要测试，保留每个进程的退出码和输入。"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "reports/q23/timeout"
from os import getuid
from pwd import getpwuid
APP = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS")
LIBS = {"xcode": APP / "Dunlin Copilot.debug.dylib", "sdk1": ROOT / "build/q23-a/libdunlin-test.dylib",
        "sdk2": ROOT / "build/q23-b/libdunlin-test.dylib"}
READY = {key: ROOT / "reports/q23/lead" / marker for key, marker in
         (("xcode", "mac1.ready"), ("sdk1", "sdk1.ready"), ("sdk2", "sdk2.ready"))}
# 当前桌面结构已扩充，只读主线全量编译后提供指纹的原位产物。
LIBS["mac2"] = LIBS["xcode"]
READY["mac2"] = ROOT / "reports/q23/lead/mac2.ready"
LIBS["sdk3"] = ROOT / "build/q23-c/libdunlin-test.dylib"
READY["sdk3"] = ROOT / "reports/q23/lead/sdk3.ready"
LIBS["sdk5"] = ROOT / "build/q23-e/libdunlin-test.dylib"
READY["sdk5"] = ROOT / "reports/q23/lead/sdk5.ready"
# 私有候选只来自本组 sdk5 源码快照的全量桌面重链，不读取早期私有混链产物。
for marker in OUT.glob("fix4*.ready"):
    if marker.stem == "fix4" or marker.stem.startswith("fix4-"):
        LIBS[marker.stem] = OUT / (marker.stem + "-link/libdunlin-test.dylib")
        READY[marker.stem] = marker
for marker in (ROOT / "reports/q23/lead").glob("mac[0-9]*.ready"):
    if marker.stem != "mac1" and marker.stem[3:].isdigit():
        LIBS[marker.stem] = LIBS["xcode"]
        READY[marker.stem] = marker
SCRIPTS = ["desktop_context_summary_timeout", "desktop_chat_aux_summary"]
INPUTS = [ROOT / "tests" / (name + ".py") for name in SCRIPTS + [
    "desktop_provider_context_recovery", "desktop_skill_draft_management", "desktop_plan_review",
    "desktop_fixture_sqlite", "desktop_catalog_native_fixture"]]


def now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def hashes(paths):
    return {str(p.relative_to(ROOT) if p.is_relative_to(ROOT) else p):
            hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}


def environment(folder):
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", LC_ALL="en_US.UTF-8",
               no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    for key in ("HOME", "TMPDIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                "CLANG_MODULE_CACHE_PATH"):
        path = folder / key.lower()
        path.mkdir(mode=0o700)
        env[key] = str(path)
    env.update(CFFIXED_USER_HOME=env["HOME"], SQLITE_TMPDIR=env["TMPDIR"])
    return env


def save(path, value):
    with path.open("x") as f:
        json.dump(value, f, ensure_ascii=False, indent=2)
        f.write("\n")


def candidate(key):
    # 本轮只读取主线程已确认完成的原位产物。重建中的旧包不得当作新候选。
    if key in ("sdk1", "xcode"):
        raise SystemExit("旧指纹仅用于离线复核。请指定 sdk2 或主线新包名。")
    if not READY[key].is_file():
        raise SystemExit("等待主线构建完成 " + str(READY[key]))
    paths = [LIBS[key]]
    bundle = LIBS[key] == LIBS["xcode"]
    if bundle:
        paths += [APP / "Dunlin Copilot", APP / "dunlin"]
    ready = READY[key].read_text()
    for path, digest in hashes(paths).items():
        label = "MacOS/" + Path(path).name if bundle else path
        if f"{digest}  {label}" not in ready.splitlines():
            raise SystemExit("候选与主线记录不符 " + path)
    return [*paths, READY[key]]


def output(name):
    if sys.platform != "darwin" or not __debug__ or Path(name).name != name or name in ("", ".", ".."):
        raise SystemExit("需要 macOS、启用断言和新运行名。")
    os.umask(0o077)
    (OUT / ".work").mkdir(parents=True, exist_ok=True)
    path = OUT / name
    path.mkdir(mode=0o700)
    return path


def run():
    name, key = sys.argv[1:]
    lib = LIBS[key]
    files = [*candidate(key), Path(__file__).resolve(), *INPUTS]
    dest = output(name)
    manifest = dict(start=now(), inputs=hashes(files), platform=platform.platform(),
                    python=sys.version, results=[])
    for script in SCRIPTS:
        with tempfile.TemporaryDirectory(dir=OUT / ".work") as directory:
            cwd = Path(directory)
            cmd = [sys.executable, "-B", str(ROOT / "tests" / (script + ".py")), str(lib), "--scratch", directory]
            with (dest / (script + ".log")).open("x") as log:
                proc = subprocess.run(cmd, env=environment(cwd), cwd=cwd, stdout=log,
                                      stderr=subprocess.STDOUT, timeout=90)
            manifest["results"].append(dict(cmd=cmd, exit=proc.returncode, at=now()))
            print(name, script, proc.returncode, flush=True)
    manifest["stable"] = hashes(files) == manifest["inputs"]
    save(dest / "manifest.json", manifest)
    return int(not manifest["stable"] or any(row["exit"] for row in manifest["results"]))


if __name__ == "__main__":
    sys.exit(run())
