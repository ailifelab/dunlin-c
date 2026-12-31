"""Xcode 发行构建与只读验收共用同一对授权。只校验签名内容，不枚举登录钥匙串。"""
from datetime import datetime, timezone
import hashlib
from pathlib import Path
import plistlib
import subprocess
import tempfile

from macos_vault_profile import APP_ID, COMMAND_APP_ID, VaultProfile, claimed_vault_entitlements


def decode_profile(path, tool):
    if not path.is_absolute() or path.resolve(strict=True) != path or not path.is_file():
        raise ValueError("描述文件必须是无别名的绝对文件路径")
    with path.open("rb") as source:
        content = source.read(2 * 1024 * 1024 + 1)
    if not content or len(content) > 2 * 1024 * 1024:
        raise ValueError("描述文件大小异常")
    result = subprocess.run([tool], input=content, stdout=subprocess.PIPE, timeout=30)
    if result.returncode:
        raise ValueError("无法校验发行描述文件的 CMS 签名和系统信任链")
    return content, plistlib.loads(result.stdout)


def release_profiles(copilot, command, team=None, signer=None):
    with tempfile.TemporaryDirectory(prefix="dunlin-profile-") as directory:
        tool = Path(directory) / "verify-profile"
        subprocess.run(["/usr/bin/xcrun", "clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-mmacosx-version-min=26.0", "-framework", "Security", "-framework", "CoreFoundation",
                        Path(__file__).with_name("macos-profile-verify.c"), "-o", tool], check=True)
        main_bytes, main = decode_profile(copilot, tool)
        child_bytes, child = decode_profile(command, tool)
    if team is None and signer is None:
        # 只读验收不查询私钥。构建时必须使用 Xcode 已选出的证书与团队。
        team, = main["TeamIdentifier"]
        cert, = main["DeveloperCertificates"]
        signer = hashlib.sha1(cert).hexdigest().upper()
    now = datetime.now(timezone.utc)
    grants = claimed_vault_entitlements(main, team, signer, now, APP_ID)
    child_grants = claimed_vault_entitlements(child, team, signer, now, COMMAND_APP_ID)
    if main["UUID"] == child["UUID"]:
        raise ValueError("Copilot 与 Command 必须各自具有独立的发行授权")
    return signer, VaultProfile(main_bytes, grants), VaultProfile(child_bytes, child_grants)
