"""复核两份 Apple 回执、分发 DMG、同名校验文件和卷内应用。只读挂载，不启动应用或提交公证。"""
import argparse
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile

from macos_release_distribution import check_distribution, run
from macos_notary import digest, is_sha256, match_image, same_sha256


def checksum(image, expected=None):
    sidecar = image.with_suffix(".dmg.sha256")
    if image.suffix != ".dmg" or not image.is_file() or image.is_symlink():
        raise ValueError("请指定 DMG 文件原路径")
    if not sidecar.is_file() or sidecar.is_symlink() or sidecar.stat().st_size > 1024:
        raise ValueError("缺少有效的同名 .dmg.sha256 文件")
    actual = digest(image)
    if expected is not None and not same_sha256(actual, expected):
        raise ValueError("镜像与指定的最终 SHA-256 不一致")
    if sidecar.read_bytes() != f"{actual}  {image.name}\n".encode():
        raise ValueError("校验文件的 SHA-256 或文件名与镜像不一致")
    return actual


def leaf(path):
    # 只提取签名中的公开证书，比较外层镜像和内层应用的实际签发身份。
    with tempfile.TemporaryDirectory() as folder:
        prefix = Path(folder) / "public"
        run("/usr/bin/codesign", "-d", "--extract-certificates=" + str(prefix), path)
        return (Path(folder) / "public0").read_bytes()


def check_image(image, expected, app_notary, dmg_notary):
    original = checksum(image, expected)
    app_receipt = match_image(image, app_notary, dmg_notary)
    run("/usr/bin/hdiutil", "verify", image)
    # 新版 macOS 已弃用 hdiutil imageinfo，读取 diskutil 提供的结构化元数据。
    info = plistlib.loads(subprocess.check_output(
        ["/usr/sbin/diskutil", "image", "--plist", "info", image], stdin=subprocess.DEVNULL, timeout=120))
    if info.get("Image Format") != "UDZO" or info.get("Encryption Info", {}).get("Is Encrypted") != 0:
        raise ValueError("需要未加密的 UDZO 镜像")
    run("/usr/bin/codesign", "--verify", "--strict", image)
    print(run("/usr/bin/xcrun", "stapler", "validate", image))
    if run("/usr/sbin/spctl", "--status") != "assessments enabled":
        raise RuntimeError("无法确认 Gatekeeper 已启用")
    policy = run("/usr/sbin/spctl", "--assess", "--type", "open", "--context",
                 "context:primary-signature", "--ignore-cache", "--no-cache", "--verbose=4", image)
    if "source=Notarized Developer ID" not in policy.splitlines():
        raise RuntimeError("Gatekeeper 未确认 DMG 的公证签名")
    print("PASS DMG 结构、签名、票据与 Gatekeeper", original, flush=True)
    # 临时目录绝不能在挂载期间被递归删除。只操作本进程排他创建的空挂载点。
    mount = Path(tempfile.mkdtemp(prefix="dunlin-readonly-")).resolve()
    try:
        run("/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-noautoopen", "-mountpoint", mount, image)
        if not os.path.ismount(mount) or not os.statvfs(mount).f_flag & os.ST_RDONLY:
            raise RuntimeError("无法确认只读挂载")
        app = mount / "Dunlin Copilot.app"
        link = mount / "Applications"
        if set(mount.iterdir()) != {app, link} or not link.is_symlink() or os.readlink(link) != "/Applications":
            raise ValueError("安装卷内容或 Applications 链接不正确")
        if app.is_symlink() or not app.is_dir() or leaf(app) != leaf(image):
            raise ValueError("应用路径或签名身份与镜像不匹配")
        metadata = plistlib.loads((app / "Contents/Info.plist").read_bytes())
        version = metadata["CFBundleShortVersionString"]
        program = app / "Contents/MacOS/Dunlin Copilot"
        if image.name != f"Dunlin-Copilot-{version}-arm64.dmg" or run("/usr/bin/lipo", "-archs", program) != "arm64":
            raise ValueError("应用版本或架构与镜像名称不符")
        check_distribution(app, app_receipt)
    finally:
        if os.path.ismount(mount):
            run("/usr/bin/hdiutil", "detach", mount)
        if mount.exists():
            mount.rmdir()
    checksum(image, original)
    print("PASS 同一签名证书、只读安装卷、内层应用、弹出及最终校验值")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--app-notary", type=Path, required=True, help="卷内应用的 ZIP 公证目录")
    parser.add_argument("--dmg-notary", type=Path, required=True, help="装订前签名 DMG 的公证目录")
    parser.add_argument("--expected-sha256", help="另行提供可信的装订后 SHA-256")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("需要原生 macOS")
    if args.expected_sha256 is not None and not is_sha256(args.expected_sha256):
        parser.error("需要 64 位十六进制 SHA-256")
    try:
        check_image(args.image.absolute(), args.expected_sha256, args.app_notary, args.dmg_notary)
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError, plistlib.InvalidFileException) as exc:
        sys.exit(str(exc))
