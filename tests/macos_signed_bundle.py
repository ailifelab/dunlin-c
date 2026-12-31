"""用实际签名包校验宿主、进程助手、权限、描述文件与资源封存。"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

from macos_project_command_runner import exercise
from macos_worker_guest_archive import check_bundled

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from macos_project_command_bundle import project_command_bundle, verify_project_command
from macos_vault_profile import (APP_ID, COMMAND_APP_ID, APP_ENTITLEMENT, GROUP_ENTITLEMENT,
                                 TEAM_ENTITLEMENT, VAULT_SUFFIX, read_development_command_profile,
                                 read_vault_profile)
from macos_workspace_runner import WORKER, helper_file, verify_digest, verify_helper


def signature(path):
    result = subprocess.run(["/usr/bin/codesign", "-d", "--xml", "--entitlements", "-",
                             "--verbose=2", path], capture_output=True, check=True)
    return result.stderr.decode(), plistlib.loads(result.stdout) if result.stdout else {}


def verify_package(app, release):
    # 与本机有效签名逐个比对，防止同名开发者、不同团队或临时签名混入。
    authority = "Developer ID Application" if release else "Apple Development"
    identities = subprocess.check_output(["/usr/bin/security", "find-identity", "-v", "-p", "codesigning"],
                                         text=True)
    options = re.findall(r'^\s*\d+\)\s+([A-F0-9]{40})\s+"' + authority + r':', identities, re.M)
    assert options, "找不到本机可用签名"

    def valid(path, identifier, certificate):
        requirement = f'anchor apple generic and identifier "{identifier}" and certificate leaf = H"{certificate}"'
        result = subprocess.run(["/usr/bin/codesign", "--verify", "--strict", "--deep",
                                 "-R=" + requirement, path], capture_output=True)
        return result.returncode == 0

    signer = next((item for item in options if valid(app, APP_ID, item)), None)
    assert signer, "主包严格验签或证书核对失败"
    _, main_claims = signature(app)
    team = main_claims[TEAM_ENTITLEMENT]
    assert re.fullmatch("[0-9A-Z]{10}", team)
    assert "com.apple.security.app-sandbox" not in main_claims

    def check(path, identifier, expected):
        assert path.resolve(strict=True) == path, path.name
        assert valid(path, identifier, signer), f"{path.name} 未通过同一 {authority} 证书严格验签"
        info, claims = signature(path)
        flags = re.search(r" flags=0x[0-9a-f]+\(([^)]+)\)", info)
        assert flags and "runtime" in flags[1].split(","), path.name
        if release:
            assert "Timestamp=" in info, path.name
        assert claims == expected, f"{path.name} 签名授权不匹配"
        print("PASS", path.name, identifier, authority, "runtime", "timestamp" if release else "development",
              "entitlements", sorted(claims), flush=True)

    contents = app / "Contents"
    command = contents / "Helpers/Dunlin Command.app"
    expected = {TEAM_ENTITLEMENT: team, GROUP_ENTITLEMENT: [f"{team}.{VAULT_SUFFIX}"]}
    for package, identifier in ((app, APP_ID), (command, COMMAND_APP_ID)):
        profile = package / "Contents/embedded.provisionprofile"
        assert profile.is_file() and profile.resolve() == profile
        claims = {**expected, APP_ENTITLEMENT: f"{team}.{identifier}"}
        if release:
            assert read_vault_profile(profile, team, signer, identifier).entitlements == claims
        elif identifier == COMMAND_APP_ID:
            assert read_development_command_profile(profile, team, signer).entitlements == claims
        if package == app:
            claims["com.apple.security.network.client"] = True
            if not release:
                claims["com.apple.security.get-task-allow"] = True
        check(package, identifier, claims)
    check(contents / "MacOS/dunlin", "org.dunlin.desktop.command", {})
    if not release:
        for name, identifier in (("Dunlin Copilot.debug.dylib", "Dunlin Copilot.debug"),
                                 ("__preview.dylib", "__preview")):
            if (contents / "MacOS" / name).exists():
                check(contents / "MacOS" / name, identifier, {})
    for name in ("docker-broker", "ssh-broker"):
        check(contents / "Helpers" / ("dunlin-" + name), "org.dunlin.desktop." + name, {})
    project = project_command_bundle(app)
    assert project
    verify_project_command(project)
    policy = ROOT / "dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements"
    runner_claims = plistlib.loads(policy.read_bytes())
    assert runner_claims["com.apple.security.app-sandbox"] is True
    check(project, "org.dunlin.desktop.project-command", runner_claims)
    macos = project / "Contents/MacOS"
    check(macos / "dunlin-project-command-supervisor", "org.dunlin.desktop.project-command-supervisor", {})
    check(macos / "npm", "org.dunlin.desktop.project-command.npm", {})
    helper = helper_file(app, WORKER)
    assert helper
    check(helper, WORKER.identifier, {"com.apple.security.virtualization": True})
    verify_helper(helper, WORKER)
    verify_digest(app, helper, WORKER)
    check_bundled(contents / "Resources", WORKER.image_names)
    print("PASS sealed worker helper, kernel and ramdisk")
    # 发行签名会改写扩展包内原生模块，严格验签并逐项核对重建后的素材摘要。
    assets = contents / "Resources/ExtensionAssets"
    manifest = json.loads((assets / "assets.json").read_text())
    assert manifest["protocol"] == "dunlin.dsh.assets"
    assert manifest["commit"] == json.loads((ROOT / "compat/dsh/pin.json").read_text())["commit"]
    hashes = {item["path"]: item["sha256"] for item in manifest["files"]}
    assert len(hashes) == len(manifest["files"])
    assert {str(path.relative_to(assets)) for path in assets.rglob("*") if path.is_file()} == set(hashes) | {"assets.json"}
    count = 0
    for name, expected in hashes.items():
        path = assets / name
        assert path.resolve() == path and path.is_relative_to(assets)
        data = path.read_bytes()
        assert hashlib.sha256(data).hexdigest() == expected, name
        if data[:4].hex() in ("cffaedfe", "cefaedfe", "feedfacf", "feedface", "cafebabe",
                              "bebafeca", "cafebabf", "bfbafeca"):
            count += 1
            if release:
                info, _ = signature(path)
                identifier = re.search(r"^Identifier=(org\.dunlin\.optional\.[-a-z]+)$", info, re.M)
                assert identifier, path.name
                check(path, identifier[1], {})
    assert count > 0
    print("PASS extension assets", len(hashes), "Mach-O", count,
          "Developer ID checked" if release else "development asset digests")
    return macos


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("--configuration", choices=["Debug", "Release"], required=True)
    parser.add_argument("--runner", action="store_true")
    args = parser.parse_args()
    app = args.app.resolve(strict=True)
    assert sys.platform == "darwin" and app.is_relative_to(ROOT / "build")
    macos = verify_package(app, args.configuration == "Release")
    if args.runner:
        # 只给签名助手传递新建测试目录的书签，不读取真实工作区或凭据。
        with tempfile.TemporaryDirectory(dir=ROOT / "build", prefix="signed-helper-") as temp:
            node = shutil.which("node")
            assert node
            exercise(Path(temp), (macos / "dunlin-project-command-supervisor",
                                  macos / "dunlin-project-command"), node)


if __name__ == "__main__":
    main()
