"""串行链接独立的 macOS 回环测试宿主。不会编译或修改应用与系统凭据适配器。"""
from pathlib import Path
import os
import subprocess
import sys

root = Path(__file__).resolve().parents[2]
os.chdir(root)
assert sys.platform == "darwin"
out = root / ".tmp/q22-secrets"
assert Path(os.environ["HOME"]).resolve() == out / "home"
assert Path(os.environ["TMPDIR"]).resolve() == out / "tmp"
debug = Path("build/desktop/xcode-Debug")
src = Path("dunlin-command/src")
native = Path("build/native-deps/macos26")
cc = ["/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang",
      "-mmacosx-version-min=26.0", "-isysroot", os.environ["SDKROOT"]]
flags = ["-Wall", "-Wextra", "-Wpedantic", "-Werror=deprecated-declarations", "-O0", "-g0",
         "-std=c11", "-D_DARWIN_C_SOURCE", "-DDUNLIN_CLI_DESKTOP_SDK", "-Iinclude", "-I" + str(native / "include"),
         "-Ibuild/native-deps/media-current/include", "-iquote", str(src)]
assert sys.argv[1:] in ([], ["--accounts"])
owner = src / "desktop_owner.c"
objects = [debug / src / (name + ".o") for name in ("policy", "input", "view")]
objects += [debug / "modules/terminal_display/display.o"]
shared = []
for file in [src / "main.c", src / "desktop_providers.c", owner, Path(__file__).with_name("vault.c"),
             Path("desktop/model_helpers.c"),
             Path("modules/plan_account/account.c"), Path("modules/deepseek_account/account.c"),
             Path("modules/account_credentials/adapter.c")]:
    obj = out / ((file.parent.name if file.stem == "account" else file.stem) + ".o")
    request = ["-Ddc_workspace_request=q22_fixture_request"] if file.stem == "desktop_providers" else []
    if file == owner:
        request = ["-Ddc_provider_usage_query=q22_fixture_usage"]
    if file.stem in ("adapter", "account"):
        shared.append(obj)
    if file.stem.startswith("desktop_") or not obj.exists() or file.stat().st_mtime_ns > obj.stat().st_mtime_ns:
        subprocess.run(cc + flags + request + ["-c", file, "-o", obj], check=True)
    objects.append(obj)
nm = str(Path(cc[0]).with_name("nm"))
imports = subprocess.check_output([nm, "-gu", out / "desktop_owner.o"])
assert b"_q22_fixture_usage" in imports and b"_dc_provider_usage_query" not in imports
libs = [debug / ("libdunlin" + name + ".a") for name in ("", "-kernel", "-desktop")]
libs += [native / "lib/libjson-c.a", "build/native-deps/media-current/lib/libcurl.a",
         native / "lib/libssl.a", native / "lib/libcrypto.a"]
frameworks = "LocalAuthentication Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics"
link = [arg for name in frameworks.split() for arg in ("-framework", name)]
binary = out / "bin/dunlin-vault-fixture"
dependencies = libs + link + ["-ledit", "-lsqlite3", "-lxml2", "-liconv", "-lz", "-lm"]
subprocess.run(cc + objects + dependencies + ["-o", binary], check=True)
imports = subprocess.check_output([nm, "-gu", binary])
assert b"SecItem" not in imports and b"SecKeychain" not in imports
subprocess.run(cc + flags + [Path(__file__).with_name("accounts.c")] + shared + dependencies +
               ["-o", out / "bin/accounts"], check=True)
print(binary.relative_to(root))
if "--accounts" in sys.argv:
    macros = ["-Ddc_plan_account_open=q22_plan_open", "-Ddc_deepseek_account_open=q22_deep_open",
              "-Dcli_model_vault_load=fixture_account_load", "-Dcli_model_vault_save=fixture_account_save",
              "-Ddc_workspace_request=fixture_account_workspace", "-DLSOpenCFURLRef=fixture_account_browser",
              "-Dcli_macos_model_migrate=fixture_account_migrate", "-Dcli_macos_model_delete=fixture_account_delete"]
    providers = out / "providers-accounts.o"
    obj = out / "catalog.o"
    subprocess.run(cc+flags+macros+["-c", src / "desktop_providers.c", "-o", providers], check=True)
    subprocess.run(cc+flags+["-c", Path(__file__).with_name("catalog.c"), "-o", obj], check=True)
    objects[objects.index(out / "desktop_providers.o")] = providers
    fixture = out / "bin/dunlin-accounts-fixture"
    subprocess.run(cc+objects+[obj]+dependencies+["-o", fixture], check=True)
    imports = subprocess.check_output([nm, "-gu", fixture])
    assert all(tag not in imports for tag in (b"SecItem", b"SecKeychain", b"LSOpenCFURLRef"))
    assert subprocess.check_output([fixture, "help"], env=dict(os.environ, Q21_ACCOUNTS_PROBE="1")) == \
        b"isolated official account fixture v1\n"
    print(fixture.relative_to(root))
