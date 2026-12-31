"""只读检查 macOS 分发权限、Apple 原始回执和已装订产物的系统评估。"""
import argparse
from collections import Counter
from pathlib import Path
import plistlib
import stat
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from macos_notary import match_app, read_receipt

VERIFY = ("/usr/bin/codesign", "--verify", "--deep", "--strict")


def permission_problem(path, mode):
    """签名不保证其他用户能进入目录或执行程序。也要拒绝可被其他用户写入的资源。"""
    if stat.S_ISDIR(mode):
        required = 0o555
    elif stat.S_ISREG(mode):
        # 主程序和独立助手即使丢失所有执行位也必须被发现。
        program = path.parent.parts[-2:] in (("Contents", "MacOS"), ("Contents", "Helpers"))
        required = 0o555 if program or mode & 0o111 else 0o444
    else:
        return "非普通文件或目录"
    if mode & 0o7022:
        return "包含特殊权限或允许组和其他用户写入"
    if mode & required != required:
        return f"缺少必要的 {required:04o} 权限位"
    return None


def check_bundle(app):
    if app.is_symlink() or not app.is_dir() or app.suffix != ".app":
        raise ValueError("请指定真实的 Release 应用目录")
    problems = Counter()
    samples = []
    for item in (app, *sorted(app.rglob("*"))):
        relative = item.relative_to(app)
        mode = item.lstat().st_mode
        reason = permission_problem(relative, mode)
        if reason:
            problems[reason] += 1
            if len(samples) < 5:
                samples.append(f"{relative} ({stat.S_IMODE(mode):04o})")
    if problems:
        raise ValueError(f"分发权限不合格 {dict(problems)}，示例 {samples}")
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    if info.get("CFBundleIdentifier") != "org.dunlin.desktop":
        raise ValueError("应用标识与 Dunlin Copilot 不符")
    print("PASS 分发权限", info["CFBundleShortVersionString"], info["CFBundleVersion"], flush=True)


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True, timeout=180)
    summary = (result.stdout + result.stderr).strip()
    if result.returncode:
        raise RuntimeError(f"{args[0]} 退出 {result.returncode}\n{summary}")
    return summary


def check_distribution(app, receipt):
    # 在只读安装卷上复用同一份已核对的应用回执，避免挂载后重新读取其他提交的日志。
    check_bundle(app)
    match_app(app, receipt)
    run(*VERIFY, "--check-notarization", app)
    print(run("/usr/bin/xcrun", "stapler", "validate", app))
    if run("/usr/sbin/spctl", "--status") != "assessments enabled":
        raise RuntimeError("无法确认 Gatekeeper 评估处于启用状态")
    assessment = run("/usr/sbin/spctl", "--assess", "--type", "execute",
                     "--ignore-cache", "--no-cache", "--verbose=4", app)
    if "source=Notarized Developer ID" not in assessment.splitlines():
        raise RuntimeError("Gatekeeper 没有确认 Notarized Developer ID")
    print("PASS Gatekeeper 无缓存评估，Notarized Developer ID")
    print(run("/usr/bin/syspolicy_check", "distribution", app))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    stage = parser.add_mutually_exclusive_group(required=True)
    stage.add_argument("--before-notarization", action="store_true", help="提交前仅检查权限和深度签名")
    stage.add_argument("--app-notary", type=Path, help="应用 ZIP 的 Apple 原始回执与提交记录目录")
    args = parser.parse_args()
    if sys.platform != "darwin":
        raise RuntimeError("需要原生 macOS")
    app = args.app.absolute()
    if args.before_notarization:
        check_bundle(app)
        run(*VERIFY, app)
        print("PASS 提交前本地检查，尚未核验公证回执、票据和 Gatekeeper")
        return
    check_distribution(app, read_receipt(args.app_notary))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError, plistlib.InvalidFileException) as exc:
        sys.exit(str(exc))
