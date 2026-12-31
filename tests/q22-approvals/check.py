"""只在 macOS 私有目录重链审批夹具和 Command，复用已有桌面静态库。"""
import hashlib
import json
import os
from pathlib import Path
import platform
import resource
import subprocess
import sys

repo = Path(__file__).resolve().parents[2]
assert repo == Path.cwd() and sys.platform == "darwin" and platform.machine() == "arm64"
assert len(sys.argv) == 2 and sys.argv[1].isalnum() and sys.argv[1].isascii()
os.umask(0o077)
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
root = repo / ".tmp/q22-approvals"
base = root / sys.argv[1]
assert base == base.resolve()
for name in ("home", "tmp"):
    (base / name).mkdir(parents=True)
env = dict(os.environ, HOME=str(base / "home"), CFFIXED_USER_HOME=str(base / "home"),
           XDG_CONFIG_HOME=str(base / "home"), XDG_CACHE_HOME=str(base / "home"),
           XDG_DATA_HOME=str(base / "home"), TMPDIR=str(base / "tmp") + "/",
           CLANG_MODULE_CACHE_PATH=str(root / "cache"), MACOSX_DEPLOYMENT_TARGET="26.0")
src = Path("tests/q22-approvals")
sdk = Path("build/q21-fx11")
core = Path("build/desktop/xcode-Debug")
native = Path("build/native-deps/macos26")
platform_dir = Path("dunlin-compact/platform")
registry = platform_dir / "workspace_registry.h"
old = "/tmp/.dunlin-workspaces-%ju"
new = str(base / "r-%ju")
assert len(new.encode()) + 10 < 96 and registry.read_text().count(old) == 1
# 仅替换夹具头文件中的注册表位置，不跳过读写冲突和目录所有权检查。
(base / "registry.h").write_text(registry.read_text().replace(old, new))
inputs = json.loads((sdk / "inputs.json").read_text())
pcre = next(Path(p) for p in inputs["command"] if p.endswith("/libpcre2-8.a"))
compiled = [Path("desktop/desktop.c"), Path("desktop/recovery.c"), Path("desktop/workspace_roots.c"),
            Path("desktop/project_files.c"), Path("desktop/ptc.c"), Path("desktop/model_helpers.c"),
            platform_dir / "tools.c", platform_dir / "macos/workspace_local_execute.c",
            platform_dir / "macos/workspace_local_publication.c"]
cli_objs = [core / "dunlin-command/src" / (name + ".o") for name in
            ("main", "desktop_owner", "desktop_owner_macos", "input", "policy", "view")]
cli_objs.append(core / "modules/terminal_display/display.o")
libraries = [core / ("lib" + name + ".a") for name in ("dunlin", "dunlin-kernel", "dunlin-desktop")]
libraries += [native / "lib/libjson-c.a", Path("build/native-deps/media-current/lib/libcurl.a"),
              native / "lib/libssl.a", native / "lib/libcrypto.a", pcre]
provider = Path("dunlin-command/src/desktop_providers.c")
fixtures = [Path("tests/macos_nested_permission_modes.c"), Path("tests/macos_assist_nested.c"),
            Path("tests/macos_assist_catalog.c"), src / "catalog.c", src / "paths.c"]
files = [Path(__file__), registry, base / "registry.h", sdk / "inputs.json", Path("desktop/temporary_paths.inc"),
         provider, Path("dunlin-command/src/desktop_grants.inc"), Path("desktop/authorization_v2.c"),
         Path("tests/cli_desktop_saved_permissions.py"), Path("tests/cli_desktop_controls.py"),
         *Path("tests").glob("q22_approvals_*.py"), *fixtures, *compiled, *cli_objs, *libraries]
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
before = {str(p): digest(p) for p in files}
print(platform.platform(), sys.version, flush=True)
print(json.dumps(before, sort_keys=True), flush=True)
cc = [Path(env["DEVELOPER_DIR"]) / "Toolchains/XcodeDefault.xctoolchain/usr/bin/clang", "-mmacosx-version-min=26.0"]
flags = ["-std=c11", "-D_DARWIN_C_SOURCE", "-DDUNLIN_WITH_DSH", "-DDUNLIN_WITH_PCRE2", "-Wall", "-Wextra",
         "-Idesktop", "-Iinclude", "-I" + str(platform_dir), "-I" + str(native / "include"),
         "-I" + str(pcre.parent.parent / "include"), "-Ivendor/libyaml/include", "-I" + env["SDKROOT"] + "/usr/include/libxml2",
         "-include", "modules/config_yaml/build_config.h", "-include", base / "registry.h"]
frameworks = [s for name in ("LocalAuthentication", "Foundation", "SystemConfiguration", "Security", "CoreFoundation",
                             "CoreServices", "ImageIO", "CoreGraphics") for s in ("-framework", name)]
link = [*libraries, *frameworks, "-ledit", "-lsqlite3", "-lxml2", "-liconv", "-lz", "-lm"]
def run(args):
    print(json.dumps(list(map(str, args))), flush=True)
    subprocess.run(args, env=env, check=True, timeout=90)
def verify(path):
    assert old.encode() not in path.read_bytes(), path
    print(digest(path), path, flush=True)
objects = []
for path in compiled:
    obj = base / (path.stem + ".o")
    run([*cc, *flags, "-c", path, "-o", obj])
    objects.append(obj)
# 重用静态对象，不触发应用打包、签名或全量 SDK 构建。
cli = base / "dunlin"
run([*cc, "-std=c11", "-D_DARWIN_C_SOURCE", "-DDUNLIN_CLI_DESKTOP_SDK", "-Wall", "-Wextra",
     "-Iinclude", "-I" + str(native / "include"), provider, *cli_objs, *objects, *link, "-o", cli])
verify(cli)
lib = base / "fixture.dylib"
run([*cc, "-dynamiclib", "-Wl,-u,_dc_open", "-Wl,-u,_dc_native_service_open_modes",
     "-Wl,-u,_dc_identity_open", "-Wl,-u,_dc_read_view", *objects, *link, "-o", lib])
verify(lib)
for fixture in (fixtures[0], fixtures[1], fixtures[3], fixtures[4]):
    extra = [fixtures[2]] if fixture in (fixtures[1], fixtures[3]) else []
    folder = base / fixture.stem
    for d in ("work", "data"):
        (folder / d).mkdir(parents=True)
    binary = folder / "check"
    run([*cc, *flags, fixture, *extra, lib, "-lsqlite3", *frameworks, "-o", binary])
    verify(binary)
    run([binary, folder / "work", folder / "data"])
run([sys.executable, "-IB", "tests/q22_approvals_audit.py", cli, lib])
assert before == {str(p): digest(p) for p in files}
print("PASS stable inputs and private registry", flush=True)
