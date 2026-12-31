#!/usr/bin/env python3
"""为只读观察和授权流程构建本地签名验收宿主，不启动模型或应用。"""
import argparse
from pathlib import Path
import plistlib
import shutil
import subprocess

from macos_project_command_bundle import project_command_bundle, verify_project_command

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("sdk", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--probe", action="store_true", help="打包不依赖网络的观察检查")
parser.add_argument("--host-broker", type=Path, help="复制正式构建的签名本机命令代理，用于字面命令路由验收")
args = parser.parse_args()
sdk = args.sdk.resolve(strict=True)
output = args.output.resolve()
if not all(root / "build" in path.parents for path in (sdk, output)):
    parser.error("测试库和新输出目录必须在仓库 build 下")
if sdk.name != "libdunlin-test.dylib" or not sdk.is_file():
    parser.error("需要 macOS 桌面测试库")

def run(*command):
    subprocess.run(command, cwd=root, check=True)

output.mkdir(parents=True, exist_ok=False)
app = output / "Observation.app"
contents = app / "Contents"
for directory in ("MacOS", "Helpers", "Frameworks"):
    (contents / directory).mkdir(parents=True)
exe = contents / "MacOS/Observation"
(contents / "Info.plist").write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier="org.dunlin.desktop.acceptance", CFBundleExecutable=exe.name,
    CFBundlePackageType="APPL", LSBackgroundOnly=True)))

# 只修改私有副本，避免其他任务重建测试库后改变已签名宿主的执行内容。
lib = contents / "Frameworks" / sdk.name
shutil.copyfile(sdk, lib)
run("install_name_tool", "-id", "@executable_path/../Frameworks/" + lib.name, lib)
run("codesign", "--force", "--sign", "-", lib)
source = "tests/macos_observation_host.c" if args.probe else "tests/macos_authorization_v2_host.c"
run("xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Iinclude", "-Idesktop",
    "-Idunlin-compact/platform/macos", "-I/opt/homebrew/opt/json-c/include",
    source, lib, "-o", exe)
run("sh", "scripts/stage-macos-project-command.sh", output, contents / "Helpers", "-")
verify_project_command(project_command_bundle(app))
if args.host_broker:
    # 仅接收本仓库已构建的正式组件，宿主仍按产品路径、签名及权限重新校验。
    broker = args.host_broker.resolve(strict=True)
    if (root / "build" not in broker.parents or broker.name != "dunlin-docker-broker" or
            broker.parent.parts[-2:] != ("Contents", "Helpers") or not broker.is_file()):
        parser.error("需要仓库 build 下应用的 Contents/Helpers/dunlin-docker-broker")
    run("codesign", "--verify", "--strict", '-R=identifier "org.dunlin.desktop.docker-broker"', broker)
    shutil.copy(broker, contents / "Helpers" / broker.name)
run("codesign", "--force", "--sign", "-", app)
run("codesign", "--verify", "--deep", "--strict", app)
print(exe)
