"""在私有目录直接编译工作树的 macOS Command，不增补注册、函数或共享构建规则。"""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parents[3]
readers = len(sys.argv) == 4 and sys.argv[3] == "--readers"
permissions = len(sys.argv) == 4 and sys.argv[3] == "--permissions"
if (not (readers or permissions) and len(sys.argv) != 3) or not re.fullmatch(r"[A-Za-z0-9_-]+", sys.argv[1]) or sys.platform != "darwin":
    sys.exit("用法 python3.12 -IB tests/q21-parity/delta/build_helpers.py TAG build/desktop/库名 [--readers|--permissions]，仅 macOS")
os.umask(0o077)
out = root / ".tmp/q21-parity" / sys.argv[1]
if out.resolve() != out:
    sys.exit("临时目录不能含链接")
out.mkdir(parents=True)
core = Path(sys.argv[2]).resolve(strict=True)
deps = root / "build/native-deps/macos26"
source = root / "dunlin-command/src"
sdk = Path("/Applications/Xcode.app/Contents/Developer")
env = dict(PATH="/usr/bin:/bin", HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp"), CLANG_MODULE_CACHE_PATH=str(out / "modcache"),
           DEVELOPER_DIR=str(sdk), MACOSX_DEPLOYMENT_TARGET="26.0",
           SDKROOT=str(sdk / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"))
for child in ("home", "tmp", "modcache"):
    (out / child).mkdir()
sources = [source / (f + ".c") for f in ("main", "view", "policy", "input", "desktop_owner", "desktop_providers")]
sources += [source / "desktop_owner_macos.m", root / "modules/terminal_display/display.c"]
# 可把当前树的两个读接口单元直接编入私有可执行文件。静态库和共享构建清单不变。
if readers:
    sources += [root / "desktop/reader.c", root / "desktop/attachment_queue.c"]
if permissions:
    sources.append(root / "desktop/permissions.c")
# 新的辅助请求回执必须与桌面 SQLite 在同一实现内读取，旧静态包尚未导出该接口。
sources.append(root / "desktop/model_helpers.c")
objects = [out / (f.stem + ".o") for f in sources]
libs = [core / f for f in ("libdunlin.a", "libdunlin-kernel.a", "libdunlin-desktop.a")]
libs += [deps / "lib/libjson-c.a", root / "build/native-deps/media-current/lib/libcurl.a",
         deps / "lib/libssl.a", deps / "lib/libcrypto.a"]
frameworks = ["LocalAuthentication", "Foundation", "SystemConfiguration", "Security", "CoreFoundation",
              "CoreServices", "ImageIO", "CoreGraphics"]
commands = []
for unit, obj in zip(sources, objects):
    flags = ["-fobjc-arc"] if unit.suffix == ".m" else []
    if unit.parent == root / "desktop":
        flags += ["-DDUNLIN_WITH_DSH", "-Ivendor/libyaml/include", "-include", "modules/config_yaml/build_config.h",
                  "-Ibuild/native-deps/media-current/include", "-I" + env["SDKROOT"] + "/usr/include/libxml2"]
    commands.append(["cc", "-mmacosx-version-min=26.0", "-Wall", "-Wextra", "-Wpedantic", "-O1", "-std=c11",
                     "-D_DARWIN_C_SOURCE", "-DDUNLIN_CLI_DESKTOP_SDK", "-Iinclude", "-I" + str(deps / "include"),
                     *flags, "-MMD", "-c", unit, "-o", obj])
commands.append(["cc", "-mmacosx-version-min=26.0", *objects, *libs,
                 *(x for f in frameworks for x in ("-framework", f)), "-ledit", "-lsqlite3", "-lxml2",
                 "-liconv", "-lz", "-lm", "-o", out / "dunlin"])


def fingerprint(inputs):
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(inputs))}


tracked = sources + libs + list(source.glob("*.inc")) + list(source.glob("*.h"))
before = fingerprint(tracked)
# 保存易与并行接线冲突的输入，取证时只允许使用通过前后哈希比对的一组。
snapshot = out / "dispatch"
snapshot.mkdir()
for unit in tracked:
    if unit.parent == source:
        (snapshot / unit.name).write_bytes(unit.read_bytes())
with (out / "build.log").open("x") as log:
    for cmd in commands:
        print(json.dumps(list(map(str, cmd))), file=log, flush=True)
        subprocess.run(cmd, cwd=root, env=env, stdout=log, stderr=log, check=True)
if before != fingerprint(tracked):
    sys.exit("编译期间文件发生变化，请换新标签复测")
for path in snapshot.iterdir():
    if (source / path.name).read_bytes() != path.read_bytes():
        sys.exit("分派快照与构建不符")
inputs = set()
for dep in out.glob("*.d"):
    for item in dep.read_text().replace("\\\n", " ").split()[1:]:
        path = (root / item).resolve()
        if root in path.parents and path.is_file():
            inputs.add(path)
record = dict(compiler=subprocess.check_output(["cc", "--version"], env=env).decode(),
              inputs=fingerprint(inputs.union(libs)), outputs=fingerprint([out / "dunlin", out / "build.log"]))
with (out / "build.json").open("x") as stream:
    json.dump(record, stream, indent=2)
print(out / "dunlin")
