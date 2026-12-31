"""独立的 macOS 架构守卫。只在本轮私有临时目录编译宿主。"""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import re
import resource
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
DEVELOPER = Path("/Applications/Xcode.app/Contents/Developer")
BIN = DEVELOPER / "Toolchains/XcodeDefault.xctoolchain/usr/bin"
SDKROOT = DEVELOPER / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
JSON = ROOT / "build/native-deps/macos26"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class Mac:
    def __init__(self, work, args):
        self.work = work
        self.root = ROOT
        self.core = (ROOT / args.core).resolve(strict=True)
        self.sdk = (ROOT / args.sdk).resolve(strict=True)
        for p in (self.core, self.sdk):
            p.relative_to(ROOT / "build")
        self.env = {k: str(work) for k in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME",
                    "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TMPDIR")}
        self.env.update(PATH="/usr/bin:/bin", LC_ALL="C", SDKROOT=str(SDKROOT),
                        DEVELOPER_DIR=str(DEVELOPER), CLANG_MODULE_CACHE_PATH=str(work / "modules"),
                        ASAN_OPTIONS="abort_on_error=1:halt_on_error=1",
                        UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        self.cc = BIN / "clang"
        self.cxx = BIN / "clang++"
        self.flags = ["-isysroot", SDKROOT, "-mmacosx-version-min=26.0", "-D_DARWIN_C_SOURCE",
                      "-I", ROOT / "include", "-isystem", JSON / "include"]
        self.json = JSON / "lib/libjson-c.a"
        self.sanitize = args.sanitize
        self.failed = []

    def run(self, cmd, source="", cwd=None, check=True, timeout=60, binary=False):
        result = subprocess.run([str(x) for x in cmd], input=source.encode() if binary else source, text=not binary,
                                capture_output=True, cwd=cwd or self.work, env=self.env,
                                timeout=timeout)
        if check and result.returncode:
            raise RuntimeError(f"{cmd[0]} exit {result.returncode}\n{result.stderr[:2000]}")
        return result

    def symbols(self, path):
        result = self.run([BIN / "nm", "-gU", path])
        return re.findall(r"^[0-9a-fA-F]+\s+[A-Z]\s+_([a-zA-Z_]\w*)$", result.stdout, re.M)

    def require(self, ok, label, detail=""):
        if not ok:
            self.failed.append(label)
        print("PASS" if ok else "FAIL", label, detail, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.ArgumentDefaultsHelpFormatter)
    parser.add_argument("--core", default="build/desktop/xcode-Debug", help="只读桌面归档与命令目录")
    parser.add_argument("--sdk", default="build/q22-b/libdunlin-test.dylib", help="同批测试动态库，清单位于相邻的 inputs.json")
    cases = ("abi", "host", "layers", "artifacts", "bridge", "owner", "budget", "negative")
    parser.add_argument("--case", choices=cases + ("all",), default="all")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    if sys.platform != "darwin" or not __debug__:
        parser.error("requires macOS and active assertions")
    if args.sanitize and args.case not in ("host", "all"):
        parser.error("--sanitize applies to the independent host")
    os.umask(0o077)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    tmp = ROOT / ".tmp/q22-architecture"
    if tmp.resolve() != tmp:
        parser.error("private build path must not be a symlink")
    tmp.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=tmp, prefix="case-") as directory:
        mac = Mac(Path(directory), args)
        print("macOS", platform.mac_ver()[0], platform.machine(), "Python", platform.python_version())
        print(mac.run([mac.cc, "--version"]).stdout.splitlines()[0])
        for path in [mac.sdk, mac.core / "libdunlin.a", mac.core / "libdunlin-kernel.a", mac.json]:
            print("INPUT", sha(path), path.relative_to(ROOT))
        for case in cases if args.case == "all" else (args.case,):
            if case == "abi":
                import public_abi
                public_abi.check(mac)
            elif case == "host":
                import host
                host.check(mac)
            else:
                import guard
                getattr(guard, case)(mac)
        print("FAILED", len(mac.failed), *mac.failed)
        return int(bool(mac.failed))


if __name__ == "__main__":
    sys.exit(main())
