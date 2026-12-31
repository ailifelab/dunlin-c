"""只重编译插件桌面服务和命令入口，其他对象来自已有的 macOS Debug 构建。"""
from hashlib import sha256
from pathlib import Path
import shlex
import os
import sys
import subprocess

private=Path("tests/q23-workbench/.scratch/fix")
assert sys.platform=="darwin" and Path(os.environ["HOME"]).parent==private.parent.resolve()
private.mkdir(mode=0o700,exist_ok=True)
calls=[
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -mmacosx-version-min=26.0 -O1 -Wall -Wextra -Werror=deprecated-declarations -std=c11 -D_DARWIN_C_SOURCE -Iinclude -Ibuild/native-deps/macos26/include -DDUNLIN_WITH_DSH -Ivendor/libyaml/include -Ibuild/native-deps/media-current/include -I/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk/usr/include/libxml2 -include modules/config_yaml/build_config.h -c desktop/extensions.c -o tests/q23-workbench/.scratch/fix/extensions.o",
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -mmacosx-version-min=26.0 -O1 -Wall -Wextra -Werror=deprecated-declarations -dynamiclib -Wl,-u,_dc_identity_open -Wl,-u,_dc_native_service_open_modes -Wl,-u,_dc_read_view tests/q23-workbench/.scratch/fix/extensions.o build/desktop/xcode-Debug/libdunlin.a build/desktop/xcode-Debug/libdunlin-kernel.a build/desktop/xcode-Debug/libdunlin-desktop.a build/native-deps/macos26/lib/libjson-c.a build/native-deps/media-current/lib/libcurl.a build/native-deps/macos26/lib/libssl.a build/native-deps/macos26/lib/libcrypto.a -framework LocalAuthentication -framework Foundation -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -ledit -lsqlite3 -lxml2 -liconv -lz -lm -o tests/q23-workbench/.scratch/fix/owned.dylib",
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -mmacosx-version-min=26.0 -O1 -Wall -Wextra -Werror=deprecated-declarations -std=c11 -D_DARWIN_C_SOURCE -Iinclude -Ibuild/native-deps/macos26/include -Wpedantic -DDUNLIN_CLI_DESKTOP_SDK -c dunlin-command/src/desktop_providers.c -o tests/q23-workbench/.scratch/fix/entry.o",
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -mmacosx-version-min=26.0 -O1 -Wall -Wextra -Werror=deprecated-declarations -std=c11 -D_DARWIN_C_SOURCE -Iinclude -Ibuild/native-deps/macos26/include -DDUNLIN_CLI_DESKTOP_SDK -Ibuild/native-deps/media-current/include -c dunlin-command/src/main.c -o tests/q23-workbench/.scratch/fix/main.o",
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -mmacosx-version-min=26.0 -O1 -Wall -Wextra -Werror=deprecated-declarations tests/q23-workbench/.scratch/fix/main.o build/desktop/xcode-Debug/dunlin-command/src/view.o build/desktop/xcode-Debug/dunlin-command/src/policy.o build/desktop/xcode-Debug/dunlin-command/src/input.o build/desktop/xcode-Debug/dunlin-command/src/desktop_owner.o build/desktop/xcode-Debug/dunlin-command/src/desktop_owner_macos.o build/desktop/xcode-Debug/modules/terminal_display/display.o tests/q23-workbench/.scratch/fix/entry.o tests/q23-workbench/.scratch/fix/extensions.o build/desktop/xcode-Debug/libdunlin.a build/desktop/xcode-Debug/libdunlin-kernel.a build/desktop/xcode-Debug/libdunlin-desktop.a build/native-deps/macos26/lib/libjson-c.a build/native-deps/media-current/lib/libcurl.a build/native-deps/macos26/lib/libssl.a build/native-deps/macos26/lib/libcrypto.a -framework LocalAuthentication -framework Foundation -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -ledit -lsqlite3 -lxml2 -liconv -lz -lm -o tests/q23-workbench/.scratch/fix/dunlin"
]


def record(path):
    print(sha256(path.read_bytes()).hexdigest(),path,flush=True)


def compile_one(line):
    args=shlex.split(line)
    target=Path(args[-1])
    assert args[-2]=="-o" and target.parent==private and not target.is_symlink()
    for arg in args[1:-2]:
        if not arg.startswith("-") and Path(arg).is_file():
            record(Path(arg))
    print(line,flush=True)
    subprocess.run(args,check=True)
    record(target)


for source in ["desktop/extension_switches.inc","dunlin-command/src/desktop_plugins.inc"]:
    record(Path(source))
for command in calls:
    compile_one(command)
