"""供 Xcode 与分发流程共用的嵌套代码策略。外层签名只由各自的构建入口执行。"""
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import subprocess

from macos_project_command_bundle import EXECUTABLES, signing_commands, verify_project_command
from macos_vault_profile import COMMAND_APP_ID
from macos_workspace_runner import seal_helper, verify_helper


magic = {bytes.fromhex(value) for value in ("cffaedfe", "cefaedfe", "feedfacf", "feedface",
                                            "cafebabe", "bebafeca", "cafebabf", "bfbafeca")}
# 只有固定的原生依赖可以随扩展资源签入，不向第三方代码授予额外权限。
native_policies = {
    "toolchain/node_modules/@esbuild/darwin-arm64/bin/esbuild": "esbuild",
    "toolchain/node_modules/@deepseek-ai/node-addon-system-darwin-arm64/bin/system.node": "system-addon",
    "toolchain/node_modules/@koromix/koffi-darwin-arm64/darwin_arm64/koffi.node": "koffi-addon",
    "toolchain/node_modules/@img/sharp-darwin-arm64/lib/sharp-darwin-arm64-0.35.5.node": "sharp-addon",
    "toolchain/node_modules/@img/sharp-libvips-darwin-arm64/lib/libvips-cpp.8.18.7.dylib": "libvips",
    "toolchain/node_modules/node-addon-require-builtin-darwin-arm64/prebuilt/darwin-arm64-napi-v9.node": "require-builtin-addon",
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verified_asset_files(tree, manifest):
    if tree.resolve(strict=True) != tree or manifest.get("protocol") != "dunlin.dsh.assets":
        raise ValueError("invalid ExtensionAssets reuse tree")
    files = {}
    for item in manifest["files"]:
        name = item["path"]
        relative = Path(name)
        path = tree / relative
        if (not name or relative.is_absolute() or relative.as_posix() != name or ".." in relative.parts or
                "\\" in name or name == "assets.json" or name in files or path.resolve(strict=True) != path or
                not path.is_file() or path.stat().st_nlink != 1 or sha(path) != item["sha256"]):
            raise ValueError("invalid ExtensionAssets reuse member: " + name)
        files[name] = item
    actual = set()
    for path in tree.rglob("*"):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError("unsupported ExtensionAssets reuse member: " + str(path.relative_to(tree)))
        if path.is_file():
            actual.add(path.relative_to(tree).as_posix())
    if actual != set(files) | {"assets.json"}:
        raise ValueError("ExtensionAssets reuse requires a complete asset manifest")
    return files


def verify_broker(path, policy):
    # 宿主桥接程序不允许随重签获取任何额外授权。
    requirement = f'-R=identifier "org.dunlin.desktop.{policy}"'
    subprocess.run(["codesign", "--verify", "--strict", requirement, path], check=True, capture_output=True)
    claims = subprocess.check_output(["codesign", "-d", "--entitlements", "-", "--xml", path],
                                     stderr=subprocess.PIPE)
    if claims and plistlib.loads(claims):
        raise ValueError(f"{policy} must not acquire entitlements")


def collect_components(app, executable, helpers, project_command, assets, *, xcode=False):
    contents = app / "Contents"
    command = contents / "MacOS/dunlin"
    embedded = contents / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
    brokers = {contents / "Helpers" / ("dunlin-" + key): key for key in ("docker-broker", "ssh-broker")}
    tree = contents / "Resources/ExtensionAssets"
    nested = []
    for path in sorted(app.rglob("*")):
        if xcode and (path.is_symlink() or not (path.is_dir() or path.is_file())):
            raise ValueError("unsupported bundle member: " + str(path.relative_to(app)))
        if not path.is_file():
            continue
        if not path.resolve().is_relative_to(app):
            raise ValueError("bundle file escapes app")
        with path.open("rb") as stream:
            if stream.read(4) not in magic:
                continue
        if path == contents / "MacOS" / executable:
            continue
        if path.stat().st_nlink != 1:
            raise ValueError("nested code has shared hardlinks")
        if project_command and path.parent == project_command / "Contents/MacOS" and path.name in EXECUTABLES:
            continue
        if xcode and path in (command, embedded):
            # 已检查上次生成的宿主。只签本次从 C 产物生成的命令和启动器。
            continue
        asset = None
        if path in helpers:
            policy = helpers[path].name
        elif path == command:
            policy = "command"
        elif path in brokers:
            policy = brokers[path]
            verify_broker(path, policy)
        else:
            if not xcode:
                # 原分发流程允许复用已验签的独立代码。Xcode 每次只接纳已知组件。
                meta = subprocess.run(["codesign", "-d", "--verbose=2", path], stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, text=True)
                if (meta.returncode == 0 and "Authority=Developer ID Application:" in meta.stdout
                        and "runtime" in meta.stdout):
                    subprocess.run(["codesign", "--verify", "--strict", path], capture_output=True, check=True)
                    continue
            asset = path.relative_to(tree).as_posix() if path.is_relative_to(tree) else None
            policy = native_policies.get(asset)
            if policy is None:
                raise ValueError("unsigned nested executable needs an explicit signing policy: " +
                                 path.relative_to(app).as_posix())
            if not assets:
                raise ValueError("nested helper asset manifest missing")
        nested.append((path, sha(path), policy, asset))
    if xcode:
        present = {path for path, _, _, _ in nested}
        native = {asset for _, _, _, asset in nested if asset}
        if not (set(brokers) | set(helpers)) <= present or native != set(native_policies):
            raise ValueError("发行包缺少规定的宿主或原生扩展")
    return nested


def stage_command(source, stage, version, profile, signer, *, xcode=False):
    bundle = stage / "Dunlin Command.app"
    launcher = stage / "dunlin"
    contents = bundle / "Contents"
    binary = contents / "MacOS/dunlin"
    binary.parent.mkdir(parents=True)
    shutil.copy2(source, binary)
    info = dict(CFBundleIdentifier=COMMAND_APP_ID, CFBundleExecutable="dunlin",
                CFBundleName="Dunlin Command", CFBundlePackageType="APPL", CFBundleVersion=version)
    if xcode:
        info["DunlinDistributionCommand"] = True
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    embedded = contents / "embedded.provisionprofile"
    embedded.write_bytes(profile.content)
    grants = stage / "command.entitlements"
    grants.write_bytes(plistlib.dumps(profile.entitlements))
    subprocess.run(["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-mmacosx-version-min=26.0",
                    "-Werror", Path(__file__).with_name("macos-embedded-command.c"), "-o", launcher], check=True)
    subprocess.run(["codesign", "--force", "--options", "runtime", "--timestamp", "--identifier", COMMAND_APP_ID,
                    "--entitlements", grants, "--sign", signer, bundle], check=True, timeout=90)
    requirement = f'-R=anchor apple generic and identifier "{COMMAND_APP_ID}" and certificate leaf = H"{signer}"'
    subprocess.run(["codesign", "--verify", "--strict", requirement, bundle], check=True)
    claims = subprocess.check_output(["codesign", "-d", "--entitlements", "-", "--xml", bundle],
                                     stderr=subprocess.PIPE)
    if plistlib.loads(claims) != profile.entitlements or embedded.read_bytes() != profile.content:
        raise RuntimeError("signed Command vault claims or embedded profile differ from preflight")
    return bundle, launcher


def sign_components(app, nested, helpers, project_command, assets, signing_identity, result):
    def run(command):
        checked = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90)
        result["commands"].append(dict(command=command, exit_code=checked.returncode, output=checked.stdout))
        if checked.returncode:
            raise RuntimeError(f"组件签名或验证失败 {Path(command[-1]).name} {checked.stdout.strip()}")
        return checked.stdout

    for path, before, policy, asset in nested:
        entitlements = []
        if path in helpers:
            identifier = helpers[path].identifier
            entitlements = ["--entitlements", str(helpers[path].entitlements)]
        elif asset:
            identifier = "org.dunlin.optional." + policy
        else:
            identifier = "org.dunlin.desktop." + policy
        run(["codesign", "--force", "--options", "runtime", "--timestamp", "--identifier",
             identifier, *entitlements, "--sign", signing_identity, str(path)])
        requirement = f'-R=anchor apple generic and identifier "{identifier}" and certificate leaf = H"{signing_identity}"'
        run(["codesign", "--verify", "--strict", requirement, str(path)])
        details = run(["codesign", "-d", "--verbose=3", str(path)])
        if "Authority=Developer ID Application:" not in details or "runtime" not in details or "Timestamp=" not in details:
            raise RuntimeError(f"发行组件缺少 Developer ID、强化运行时或可信时间戳 {path.name}")
        if path in helpers:
            verify_helper(path, helpers[path])
        after = sha(path)
        relative = "Contents/MacOS/dunlin" if policy == "command" else str(path.relative_to(app))
        result["nested_code"].append(dict(path=relative, source_sha256=before, signed_sha256=after))
        if asset:
            item = next((v for v in assets["files"] if v["path"] == asset), None)
            if item is None:
                raise RuntimeError("nested helper missing from asset manifest")
            item["sha256"] = after
    if any(asset for _, _, _, asset in nested):
        manifest = app / "Contents/Resources/ExtensionAssets/assets.json"
        manifest.write_text(json.dumps(assets, indent=2) + "\n")
    if project_command:
        for command in signing_commands(project_command, signing_identity, "--timestamp"):
            run(command)
        verify_project_command(project_command)
    # 时间戳改变了二进制字节，必须在外层资源密封前重算 Worker 摘要。
    for helper in helpers.values():
        seal_helper(app, helper)
