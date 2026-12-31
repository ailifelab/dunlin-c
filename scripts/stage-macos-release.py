#!/usr/bin/env python3
"""只在 Xcode 的原位 Developer ID 构建中装配内嵌组件，不触碰主应用的签名。"""
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

from macos_project_command_bundle import project_command_bundle, verify_project_command
from macos_release_components import (collect_components, magic, sha, sign_components, stage_command,
                                      verified_asset_files)
from macos_release_profiles import release_profiles
from macos_vault_profile import APP_ID, COMMAND_APP_ID
from macos_workspace_runner import HELPERS, helper_file, verify_digest, verify_helper


ROOT = Path(__file__).resolve().parents[1]


def check_destination(nested, entry, team):
    if entry.is_symlink() or (entry.exists() and (entry.resolve() != entry or not entry.is_file()
                                                 or entry.stat().st_nlink != 1)):
        raise ValueError("Command 启动器路径异常")
    if nested.is_symlink() or nested.resolve() != nested or entry.resolve() != entry:
        raise ValueError("不允许通过别名替换 Command")
    if entry.exists():
        # 允许从旧版 Release 的平面命令升级，拒绝覆盖无关程序。
        subprocess.run(["codesign", "--verify", "--strict",
                        '-R=identifier "org.dunlin.desktop.command"', entry], check=True)
    if not nested.exists():
        return
    # 只更新同一团队生成的发行宿主，禁止误删开发包或用户放入的其他文件。
    allowed = {"Contents/Info.plist", "Contents/MacOS/dunlin", "Contents/embedded.provisionprofile",
               "Contents/_CodeSignature/CodeResources"}
    found = set()
    for path in nested.rglob("*"):
        if path.is_symlink() or not (path.is_dir() or (path.is_file() and path.stat().st_nlink == 1)):
            raise ValueError("旧 Command 含有链接或特殊文件")
        name = str(path.relative_to(nested))
        if path.is_file():
            found.add(name)
        elif name not in {"Contents", "Contents/MacOS", "Contents/_CodeSignature"}:
            raise ValueError("旧 Command 中有未知目录")
    if found != allowed:
        raise ValueError("旧 Command 不是标准发行组件")
    info = plistlib.loads((nested / "Contents/Info.plist").read_bytes())
    if (info.get("DunlinDistributionCommand") is not True or info.get("CFBundleIdentifier") != COMMAND_APP_ID
            or info.get("CFBundleExecutable") != "dunlin"):
        raise ValueError("不能覆盖其他来源的 Command")
    requirement = (f'anchor apple generic and identifier "{COMMAND_APP_ID}" and '
                   f'certificate leaf[subject.OU] = "{team}" and '
                   'certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    subprocess.run(["codesign", "--verify", "--strict", "-R=" + requirement, nested], check=True)


def publish(stage, bundle, launcher, nested, entry):
    old = stage / "previous"
    if nested.exists():
        nested.rename(old)
    try:
        bundle.rename(nested)
        try:
            launcher.replace(entry)
        except OSError:
            nested.rename(bundle)
            raise
    except OSError:
        if old.exists():
            old.rename(nested)
        raise


def stage_release(mode, source, app):
    env = os.environ
    team = env.get("DEVELOPMENT_TEAM", "")
    signer = env.get("EXPANDED_CODE_SIGN_IDENTITY", "").upper()
    if (env.get("CONFIGURATION") != "Release" or env.get("CODE_SIGNING_ALLOWED") != "YES"
            or env.get("PRODUCT_BUNDLE_IDENTIFIER") != APP_ID
            or env.get("CODE_SIGN_INJECT_BASE_ENTITLEMENTS") != "NO"
            or not env.get("EXPANDED_CODE_SIGN_IDENTITY_NAME", "").startswith("Developer ID Application:")
            or not re.fullmatch("[A-F0-9]{40}", signer) or not re.fullmatch("[A-Z0-9]{10}", team)):
        raise ValueError("需要 Xcode 的 Copilot Release 目标和本机 Developer ID Application 签名")
    if "--timestamp" not in env.get("OTHER_CODE_SIGN_FLAGS", "").split() or "--timestamp=none" in env["OTHER_CODE_SIGN_FLAGS"]:
        raise ValueError("Release 需要启用可信时间戳")
    if not env.get("DUNLIN_COMMAND_PROFILE"):
        raise ValueError("请在 Signing.local.xcconfig 中指定 DUNLIN_COMMAND_PROFILE[config=Release] 的绝对路径")
    if (Path(env["PROJECT_FILE_PATH"]).resolve(strict=True) != ROOT / "dunlin-copilot/macos/DunlinCopilot.xcodeproj"
            or app != Path(env["TARGET_BUILD_DIR"]) / env["WRAPPER_NAME"] or app.resolve(strict=True) != app
            or app.name != "Dunlin Copilot.app" or not app.is_dir()):
        raise ValueError("发行目标路径不符合当前 Xcode 工程")
    source = source.absolute()
    if (source != ROOT / env["DUNLIN_CORE_BUILD_DIR"] / "dunlin" or source.resolve(strict=True) != source
            or not source.is_relative_to(ROOT / "build") or not source.is_file() or source.stat().st_nlink != 1):
        raise ValueError("需要当前 C 构建目录的 Command")
    with source.open("rb") as binary:
        if binary.read(4) not in magic:
            raise ValueError("Command 不是可签名的原生程序")
    contents = app / "Contents"
    nested = contents / "Helpers/Dunlin Command.app"
    entry = contents / "MacOS/dunlin"
    check_destination(nested, entry, team)
    _, _, command_profile = release_profiles(contents / "embedded.provisionprofile",
                                             Path(env["DUNLIN_COMMAND_PROFILE"]), team, signer)
    if mode == "check":
        print("PASS Release 已检查两份授权与 Xcode 身份")
        return
    if mode != "sign":
        raise ValueError("未知的发行组件构建阶段")
    project = project_command_bundle(app)
    if not project:
        raise ValueError("缺少项目命令宿主")
    verify_project_command(project)
    helpers = {}
    for helper in HELPERS:
        path = helper_file(app, helper)
        if not path:
            raise ValueError(f"发行包缺少 {helper.name}")
        verify_helper(path, helper)
        verify_digest(app, path, helper)
        helpers[path] = helper
    tree = contents / "Resources/ExtensionAssets"
    manifest = tree / "assets.json"
    if manifest.resolve(strict=True) != manifest or not manifest.is_file() or manifest.stat().st_nlink != 1:
        raise ValueError("原生扩展清单路径异常")
    assets = json.loads(manifest.read_bytes())
    verified_asset_files(tree, assets)
    components = collect_components(app, env["EXECUTABLE_NAME"], helpers, project, assets, xcode=True)
    with tempfile.TemporaryDirectory(dir=app.parent, prefix=".dunlin-release-cli-") as folder:
        stage = Path(folder)
        bundle, launcher = stage_command(source, stage, env["CURRENT_PROJECT_VERSION"], command_profile,
                                         signer, xcode=True)
        components.append((launcher, sha(launcher), "command", None))
        sign_components(app, components, helpers, project, assets, signer, {"commands": [], "nested_code": []})
        check_destination(nested, entry, team)
        publish(stage, bundle, launcher, nested, entry)
    print("PASS Release 已签名内嵌命令、项目命令、桥接、Worker 与原生扩展，已更新摘要")


if __name__ == "__main__":
    try:
        stage_release(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]))
    except (ValueError, OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"error: 无法装配 Release 组件，{error}")
