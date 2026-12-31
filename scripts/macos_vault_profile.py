"""Preflight the private Dunlin vault capability for Developer ID signing."""

from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import plistlib
import re
import subprocess


APP_ID = "org.dunlin.desktop"
COMMAND_APP_ID = "org.dunlin.command"
VAULT_SUFFIX = "org.dunlin.desktop.vault"
APP_ENTITLEMENT = "com.apple.application-identifier"
TEAM_ENTITLEMENT = "com.apple.developer.team-identifier"
GROUP_ENTITLEMENT = "keychain-access-groups"


@dataclass(frozen=True)
class VaultProfile:
    content: bytes
    entitlements: dict


def _utc(value):
    if not isinstance(value, datetime):
        raise ValueError("vault profile requires a validity window")
    if value.tzinfo is None:
        return value.replace(tzinfo=timezone.utc)
    return value.astimezone(timezone.utc)


def _authorized_claims(profile, team, certificate, now):
    if not re.fullmatch(r"[A-Z0-9]{10}", team) or not re.fullmatch(r"[A-F0-9]{40}", certificate):
        raise ValueError("invalid signing identity")
    if not isinstance(profile.get("Platform"), list) or "OSX" not in profile["Platform"]:
        raise ValueError("vault profile must target macOS")
    if not _utc(profile.get("CreationDate")) <= _utc(now) < _utc(profile.get("ExpirationDate")):
        raise ValueError("vault profile is outside its validity window")
    if not isinstance(profile.get("TeamIdentifier"), list) or team not in profile["TeamIdentifier"]:
        raise ValueError("vault profile does not belong to the signing team")
    certificates = profile.get("DeveloperCertificates")
    if not isinstance(certificates, list) or not any(
            isinstance(item, bytes) and hashlib.sha1(item).hexdigest().upper() == certificate
            for item in certificates):
        raise ValueError("vault profile does not authorize the signing certificate")

    allowed = profile.get("Entitlements", {})
    group = f"{team}.{VAULT_SUFFIX}"
    if not isinstance(allowed, dict) or allowed.get(TEAM_ENTITLEMENT) != team:
        raise ValueError("vault profile does not authorize the signing team")
    groups = allowed.get(GROUP_ENTITLEMENT, [])
    if not isinstance(groups, list) or not any(item in (group, f"{team}.*") for item in groups):
        raise ValueError("vault profile does not authorize the private desktop vault")
    return allowed, group


def claimed_vault_entitlements(profile, team, certificate, now, app_id=APP_ID):
    """核对正式分发授权，始终要求唯一、精确的应用标识。"""
    if not isinstance(profile, dict) or profile.get("ProvisionsAllDevices") is not True:
        raise ValueError("vault profile must allow Developer ID distribution")
    allowed, group = _authorized_claims(profile, team, certificate, now)
    app = f"{team}.{app_id}"
    if (allowed.get(APP_ENTITLEMENT) != app
            or allowed.get("com.apple.security.get-task-allow", False) is not False
            or allowed.get("get-task-allow", False) is not False):
        raise ValueError(f"vault profile must authorize the exact application identity {app_id}")
    return {APP_ENTITLEMENT: app, TEAM_ENTITLEMENT: team, GROUP_ENTITLEMENT: [group]}


def development_command_entitlements(profile, team, certificate, now, target_device=None):
    """仅供 Xcode Debug 设备开发签名。只声明 Command 自己的标识和项目共享组。"""
    if not isinstance(profile, dict) or profile.get("ProvisionsAllDevices", False) is not False:
        raise ValueError("Command 需要针对开发设备的 macOS 描述文件")
    devices = profile.get("ProvisionedDevices")
    if (not isinstance(devices, list) or not devices or
            not all(isinstance(device, str) and device for device in devices) or
            profile.get("ApplicationIdentifierPrefix") != [team]):
        raise ValueError("开发描述文件缺少设备或应用前缀")
    if target_device and target_device.upper() not in {device.upper() for device in devices}:
        raise ValueError("当前 Mac 不在开发授权范围内，请检查 DUNLIN_COMMAND_DEVELOPMENT_PROFILE")
    allowed, group = _authorized_claims(profile, team, certificate, now)
    app = f"{team}.{COMMAND_APP_ID}"
    if allowed.get(APP_ENTITLEMENT) not in (app, f"{team}.*"):
        raise ValueError("该开发描述文件不允许 org.dunlin.command，请指定 DUNLIN_COMMAND_DEVELOPMENT_PROFILE")
    return {APP_ENTITLEMENT: app, TEAM_ENTITLEMENT: team, GROUP_ENTITLEMENT: [group]}


def _read_profile(source):
    # Capture one snapshot so the bytes checked here are the bytes embedded.
    with source.open("rb") as stream:
        content = stream.read(2 * 1024 * 1024 + 1)
    if not content or len(content) > 2 * 1024 * 1024:
        raise ValueError("invalid vault profile size")
    output = subprocess.run(["/usr/bin/security", "cms", "-D"], input=content,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    return content, plistlib.loads(output.stdout)


def read_vault_profile(source, team, certificate, app_id=APP_ID):
    content, profile = _read_profile(source)
    grants = claimed_vault_entitlements(profile, team, certificate, datetime.now(timezone.utc), app_id)
    return VaultProfile(content, grants)


def read_development_command_profile(source, team, certificate, target_device=None):
    content, profile = _read_profile(source)
    grants = development_command_entitlements(profile, team, certificate, datetime.now(timezone.utc), target_device)
    return VaultProfile(content, grants)
