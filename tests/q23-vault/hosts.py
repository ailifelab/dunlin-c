"""串行编译独立测试边界，产品对象只读，所有产物落在专属目录。"""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
os.chdir(root)
out = root/"reports/q23/vault/.work"
assert __debug__ and sys.platform == "darwin" and out.resolve() == out
assert Path(os.environ["VWORK"]) == out
assert Path(os.environ["HOME"]).resolve() == out/"home"
assert Path(os.environ["TMPDIR"]).resolve() == out/"tmp"
binpath = out/"bin"
binpath.mkdir(exist_ok=True)
tools = Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin"
debug = Path("build/desktop/xcode-Debug")
src = Path("dunlin-command/src")
native = Path("build/native-deps/macos26")
cc = [tools/"clang", "-mmacosx-version-min=26.0", "-isysroot", os.environ["SDKROOT"]]
flags = ["-Wall", "-Wextra", "-Wpedantic", "-Werror=deprecated-declarations", "-O0", "-g0",
         "-std=c11", "-D_DARWIN_C_SOURCE", "-DDUNLIN_CLI_DESKTOP_SDK", "-Iinclude", "-I"+str(native/"include"),
         "-Ibuild/native-deps/media-current/include", "-iquote", str(src)]
libs = [debug/("libdunlin"+name+".a") for name in ("", "-kernel", "-desktop")]
libs += [native/"lib/libjson-c.a", Path("build/native-deps/media-current/lib/libcurl.a"),
         native/"lib/libssl.a", native/"lib/libcrypto.a"]
frameworks = "LocalAuthentication Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics"
link = [arg for name in frameworks.split() for arg in ("-framework", name)]
deps = libs + link + ["-ledit", "-lsqlite3", "-lxml2", "-liconv", "-lz", "-lm"]
main = [debug/src/(name+".o") for name in ("main", "policy", "input", "view", "desktop_owner")]
main += [debug/"modules/terminal_display/display.o"]


def run(args):
    print(shlex.join(map(str, args)), flush=True)
    subprocess.run(args, check=True)


def fingerprint(path):
    print(hashlib.sha256(Path(path).read_bytes()).hexdigest(), path, flush=True)


def build(name, path, *definitions):
    obj = out/(name+".o")
    fingerprint(path)
    run(cc+flags+["-D"+d for d in definitions]+["-c", path, "-o", obj])
    return obj


def audit(binary, browser=True):
    imports = subprocess.check_output([tools/"nm", "-gu", binary])
    for key in [b"SecItem", b"SecKeychain"]+([b"LSOpenCFURLRef"] if browser else []):
        assert key not in imports, key
    print("PASS no system vault imports", "or browser" if browser else "", flush=True)
    fingerprint(binary)


def executable(name, objects, browser=True):
    binary = binpath/name
    run(cc+objects+deps+["-o", binary])
    audit(binary, browser)
    return binary


def command():
    for p in main+libs:
        fingerprint(p)
    fixture = Path("tests/q22-secrets")
    vault = build("fake-vault", fixture/"vault.c")
    account = build("account-providers", src/"desktop_providers.c", "dc_plan_account_open=q22_plan_open",
                    "dc_deepseek_account_open=q22_deep_open", "cli_model_vault_load=fixture_account_load",
                    "cli_model_vault_save=fixture_account_save", "dc_workspace_request=fixture_account_workspace",
                    "LSOpenCFURLRef=fixture_account_browser", "cli_macos_model_migrate=fixture_account_migrate",
                    "cli_macos_model_delete=fixture_account_delete")
    catalog = build("catalog", fixture/"catalog.c")
    test = executable("dunlin-accounts-fixture", main+[vault, account, catalog])
    assert subprocess.check_output([test, "help"], env=dict(os.environ, Q21_ACCOUNTS_PROBE="1")) == \
        b"isolated official account fixture v1\n"
    providers = build("fake-providers", src/"desktop_providers.c", "dc_workspace_request=q22_fixture_request")
    owner = build("fake-owner", src/"desktop_owner.c", "dc_provider_usage_query=n01_usage")
    probe = build("fake-probe", Path("tests/q22-n01/usage.c"))
    independent = [obj for obj in main if obj.stem != "desktop_owner"]
    executable("dunlin-vault-fixture", independent+[vault, providers, owner, probe], browser=False)


if __name__ == "__main__":
    command()
