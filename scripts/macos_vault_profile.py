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


def claimed_vault_entitlements(profile, team, certificate, now, app_id=APP_ID):
    """Check decoded profile constraints. macOS validates the embedded profile."""
    if not re.fullmatch(r"[A-Z0-9]{10}", team) or not re.fullmatch(r"[A-F0-9]{40}", certificate):
        raise ValueError("invalid Developer ID signing identity")
    if not isinstance(profile, dict) or profile.get("ProvisionsAllDevices") is not True:
        raise ValueError("vault profile must allow Developer ID distribution")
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
    app = f"{team}.{app_id}"
    group = f"{team}.{VAULT_SUFFIX}"
    if (not isinstance(allowed, dict) or allowed.get(APP_ENTITLEMENT) != app or allowed.get(TEAM_ENTITLEMENT) != team
            or allowed.get("com.apple.security.get-task-allow", False) is not False
            or allowed.get("get-task-allow", False) is not False):
        raise ValueError(f"vault profile must authorize the exact application identity {app_id}")
    groups = allowed.get(GROUP_ENTITLEMENT, [])
    if not isinstance(groups, list) or not any(item in (group, f"{team}.*") for item in groups):
        raise ValueError("vault profile does not authorize the private desktop vault")
    return {APP_ENTITLEMENT: app, TEAM_ENTITLEMENT: team, GROUP_ENTITLEMENT: [group]}


def read_vault_profile(source, team, certificate, app_id=APP_ID):
    # Capture one snapshot so the bytes checked here are the bytes embedded.
    with source.open("rb") as stream:
        content = stream.read(2 * 1024 * 1024 + 1)
    if not content or len(content) > 2 * 1024 * 1024:
        raise ValueError("invalid vault profile size")
    output = subprocess.run(["/usr/bin/security", "cms", "-D"], input=content,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    grants = claimed_vault_entitlements(plistlib.loads(output.stdout), team, certificate,
                                        datetime.now(timezone.utc), app_id)
    return VaultProfile(content, grants)
