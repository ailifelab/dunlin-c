"""只读核对 macOS Release 全部可执行文件、原描述文件、授权、时间戳及资源摘要。"""
from pathlib import Path
import argparse
import hashlib
import json
import plistlib
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from macos_vault_profile import APP_ID, COMMAND_APP_ID, TEAM_ENTITLEMENT
from macos_release_profiles import release_profiles
from macos_workspace_runner import WORKER, helper_file, verify_digest
from macos_worker_guest_archive import check_bundled
from macos_project_command_bundle import ENTITLEMENTS, project_command_bundle


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def audit(product, main_profile, command_profile):
    # 只读给定的描述文件，签名证书取自分发授权，不枚举钥匙串中的身份或凭据。
    fingerprint, main_grant, child_grant = release_profiles(main_profile, command_profile)
    team = main_grant.entitlements[TEAM_ENTITLEMENT]
    errors = []
    targets = {}
    actual = set()
    app = product.resolve(strict=True)
    contents = app / "Contents"
    helpers = contents / "Helpers"
    command = helpers / "Dunlin Command.app"
    project = project_command_bundle(app)
    assert project is not None

    def check(target, identifier, expected):
        if not target.exists():
            errors.append((identifier, "missing"))
            return
        assert target.resolve() == target and identifier not in targets
        exe = target
        if target.is_dir():
            info = plistlib.loads((target / "Contents/Info.plist").read_bytes())
            assert info["CFBundleIdentifier"] == identifier
            exe = target / "Contents/MacOS" / info["CFBundleExecutable"]
        assert exe.is_file() and exe.resolve() == exe and exe.stat().st_nlink == 1
        targets[identifier] = digest(exe)
        actual.add(exe)
        base = ["/usr/bin/codesign", "--verify", "--strict", "--deep"]
        requirement = (f'anchor apple generic and identifier "{identifier}" and certificate leaf = H"{fingerprint}" '
                       'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
        problems = []
        if subprocess.run(base + ["-R=" + requirement, target], capture_output=True).returncode:
            problems.append("certificate/identifier/strict")
        meta = subprocess.run(["/usr/bin/codesign", "-d", "--xml", "--entitlements", "-", "-vvv", target],
                              capture_output=True, check=True)
        description = meta.stderr.decode()
        claims = plistlib.loads(meta.stdout) if meta.stdout else {}
        if not re.search(r"flags=0x[0-9a-f]+\([^)]*\bruntime\b", description):
            problems.append("runtime")
        if "Authority=Developer ID Application:" not in description or f"TeamIdentifier={team}\n" not in description:
            problems.append("identity")
        if "\nTimestamp=" not in description:
            problems.append("timestamp")
        if claims != expected:
            problems.append("claims " + str(sorted(k for k in set(claims) | set(expected)
                                                   if claims.get(k) != expected.get(k))))
        if problems:
            errors.append((identifier, problems))
        else:
            print("PASS", identifier, targets[identifier])

    for target, grants, identifier in ((app, main_grant, APP_ID), (command, child_grant, COMMAND_APP_ID)):
        embedded = target / "Contents/embedded.provisionprofile"
        if not embedded.is_file() or embedded.is_symlink() or embedded.read_bytes() != grants.content:
            errors.append((identifier, "embedded profile"))
        expected = dict(grants.entitlements)
        if target == app:
            expected["com.apple.security.network.client"] = True
        check(target, identifier, expected)
    check(contents / "MacOS/dunlin", APP_ID + ".command", {})
    check(project, APP_ID + ".project-command", plistlib.loads(ENTITLEMENTS.read_bytes()))
    check(project / "Contents/MacOS/npm", APP_ID + ".project-command.npm", {})
    check(project / "Contents/MacOS/dunlin-project-command-supervisor", APP_ID + ".project-command-supervisor", {})
    for broker in ("ssh", "docker"):
        check(helpers / ("dunlin-" + broker + "-broker"), APP_ID + "." + broker + "-broker", {})
    worker = helper_file(app, WORKER)
    assert worker is not None
    check(worker, WORKER.identifier, {"com.apple.security.virtualization": True})
    verify_digest(app, worker, WORKER)
    check_bundled(contents / "Resources", WORKER.image_names)
    print("PASS worker seal and both pinned Guest inputs")

    assets = contents / "Resources/ExtensionAssets"
    manifest = json.loads((assets / "assets.json").read_bytes())
    assert manifest["protocol"] == "dunlin.dsh.assets"
    assert manifest["commit"] == json.loads((ROOT / "compat/dsh/pin.json").read_bytes())["commit"]
    files = set()
    policies = {
        "toolchain/node_modules/@esbuild/darwin-arm64/bin/esbuild": "esbuild",
        "toolchain/node_modules/@deepseek-ai/node-addon-system-darwin-arm64/bin/system.node": "system-addon",
        "toolchain/node_modules/@koromix/koffi-darwin-arm64/darwin_arm64/koffi.node": "koffi-addon",
        "toolchain/node_modules/@img/sharp-darwin-arm64/lib/sharp-darwin-arm64-0.35.5.node": "sharp-addon",
        "toolchain/node_modules/@img/sharp-libvips-darwin-arm64/lib/libvips-cpp.8.18.7.dylib": "libvips",
        "toolchain/node_modules/node-addon-require-builtin-darwin-arm64/prebuilt/darwin-arm64-napi-v9.node": "require-builtin-addon",
    }
    for row in manifest["files"]:
        path = assets / row["path"]
        assert path.resolve(strict=True) == path and path.is_relative_to(assets) and path not in files
        assert path.is_file() and digest(path) == row["sha256"]
        files.add(path)
        if row["path"] in policies:
            check(path, "org.dunlin.optional." + policies.pop(row["path"]), {})
    assert not policies, policies
    assert {p for p in assets.rglob("*") if p.is_file()} == files | {assets / "assets.json"}
    print("PASS", len(files), "ExtensionAssets members and exact digests")
    magic = {bytes.fromhex(s) for s in ("cffaedfe", "cefaedfe", "feedfacf", "feedface",
                                        "cafebabe", "bebafeca", "cafebabf", "bfbafeca")}
    native = set()
    for path in contents.rglob("*"):
        assert not path.is_symlink()
        if path.is_file():
            with path.open("rb") as f:
                if f.read(4) in magic:
                    native.add(path)
    assert native == actual, native ^ actual
    for name, problems in errors:
        print("FAIL", name, problems)
    assert not errors and len(targets) == len(actual) == 15
    print("PASS 15/15 same Developer ID, exact entitlements, hardened runtime, timestamps and two original profiles")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("copilot_profile", type=Path)
    parser.add_argument("command_profile", type=Path)
    if not __debug__ or sys.platform != "darwin":
        parser.error("需要在 macOS 启用断言运行")
    args = parser.parse_args()
    audit(args.app, args.copilot_profile, args.command_profile)
