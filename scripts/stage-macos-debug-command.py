#!/usr/bin/env python3
"""仅在 Xcode 开发构建内装配独立签名的 Command。主进程不转发凭据。"""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

from macos_vault_profile import COMMAND_APP_ID, read_development_command_profile


def stage(source, app):
    env = os.environ
    if (env.get("CONFIGURATION") != "Debug" or env.get("CODE_SIGNING_ALLOWED") != "YES" or
            env.get("PRODUCT_BUNDLE_IDENTIFIER") != "org.dunlin.desktop"):
        raise ValueError("仅支持 Copilot Debug 设备签名")
    target = (Path(env["TARGET_BUILD_DIR"]) / env["WRAPPER_NAME"]).resolve(strict=True)
    if source.is_symlink() or not source.is_file() or app.resolve(strict=True) != target or app.is_symlink():
        raise ValueError("无效的 Command 输入或 Debug 目标")
    team = env["DEVELOPMENT_TEAM"]
    signer = env["EXPANDED_CODE_SIGN_IDENTITY"].upper()
    contents = target / "Contents"
    nested = contents / "Helpers/Dunlin Command.app"
    executable = contents / "MacOS/dunlin"
    for dest in (nested, executable):
        if dest.resolve() != dest or dest.is_symlink():
            raise ValueError("构建输出不能指向别处")
    if nested.exists():
        # 只允许替换同一脚本此前装配的调试包，保留其它来源的副本供核查。
        old = plistlib.loads((nested / "Contents/Info.plist").read_bytes())
        if old.get("CFBundleIdentifier") != COMMAND_APP_ID or old.get("DunlinDevelopmentCommand") is not True:
            raise ValueError("拒绝替换不属于当前开发入口的 Command")
    if executable.exists() and (not executable.is_file() or executable.stat().st_nlink != 1):
        raise ValueError("无效的命令启动器输出")
    override = env.get("DUNLIN_COMMAND_DEVELOPMENT_PROFILE")
    profile = Path(override) if override else contents / "embedded.provisionprofile"
    if not profile.is_absolute() or not profile.is_file() or profile.is_symlink():
        raise ValueError("找不到有效的 Xcode 开发授权。请将 DUNLIN_COMMAND_DEVELOPMENT_PROFILE 设为 Command 开发描述文件的绝对路径")
    vault = read_development_command_profile(profile, team, signer, env.get("TARGET_DEVICE_IDENTIFIER"))
    with tempfile.TemporaryDirectory(dir=target.parent, prefix=".dunlin-dev-cli-") as folder:
        stage_dir = Path(folder)
        bundle = stage_dir / nested.name
        payload = bundle / "Contents"
        (payload / "MacOS").mkdir(parents=True)
        shutil.copy2(source, payload / "MacOS/dunlin")
        os.chmod(payload / "MacOS/dunlin", 0o755)
        info = dict(CFBundleIdentifier=COMMAND_APP_ID, CFBundleExecutable="dunlin",
                    CFBundleName="Dunlin Command", CFBundlePackageType="APPL",
                    CFBundleVersion=env["CURRENT_PROJECT_VERSION"],
                    CFBundleShortVersionString=env["MARKETING_VERSION"],
                    DunlinDevelopmentCommand=True)
        (payload / "Info.plist").write_bytes(plistlib.dumps(info))
        embedded = payload / "embedded.provisionprofile"
        embedded.write_bytes(vault.content)
        claims = stage_dir / "command.entitlements"
        claims.write_bytes(plistlib.dumps(vault.entitlements))
        launcher = stage_dir / "dunlin"
        subprocess.run(["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE",
                        "-mmacosx-version-min=26.0", "-Werror",
                        Path(__file__).with_name("macos-embedded-command.c"), "-o", launcher], check=True)
        sign = ["/usr/bin/codesign", "--force", "--options", "runtime", "--timestamp=none", "--sign", signer]
        subprocess.run(sign + ["--identifier", COMMAND_APP_ID, "--entitlements", claims, bundle], check=True)
        subprocess.run(sign + ["--identifier", "org.dunlin.desktop.command", launcher], check=True)
        requirement = 'anchor apple generic and identifier "{}" and certificate leaf = H"{}"'
        for file, identifier in [(bundle, COMMAND_APP_ID), (launcher, "org.dunlin.desktop.command")]:
            subprocess.run(["/usr/bin/codesign", "--verify", "--strict",
                            "-R=" + requirement.format(identifier, signer), file], check=True)
        if embedded.read_bytes() != vault.content:
            raise ValueError("签名期间 Command 描述文件发生变化")
        # 两个签名完成后再替换。启动器始终执行本应用内的独立 Command。
        previous = stage_dir / "previous"
        nested.parent.mkdir(exist_ok=True)
        if nested.exists():
            nested.rename(previous)
        try:
            bundle.rename(nested)
            launcher.replace(executable)
        except OSError:
            if nested.exists() and not bundle.exists():
                nested.rename(bundle)
            if previous.exists():
                previous.rename(nested)
            raise


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("需要 Command 和 Xcode 当前目标的路径")
    try:
        stage(Path(sys.argv[1]), Path(sys.argv[2]))
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as exc:
        raise SystemExit("error: 无法装配签名的开发版 Command。{}".format(exc))
