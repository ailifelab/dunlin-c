"""取回 Apple 原始公证日志并核对发行产物。只在指定 --staple 且检查通过后装订，不提交或重签。"""
import argparse
from collections import Counter
from datetime import datetime
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
from typing import NamedTuple
from uuid import UUID

from macos_project_command_bundle import IDENTIFIER as PROJECT_ID
from macos_release_components import magic
from macos_vault_profile import APP_ID, COMMAND_APP_ID

APP_NAME = "Dunlin Copilot.app"


class Receipt(NamedTuple):
    job: str
    entries: Counter
    outer: str


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def require(condition, reason):
    # 正式发布即使在 python -O 下也必须拒绝不完整的证据。
    if not condition:
        raise ValueError(reason)


def is_sha256(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-fA-F]{64}", value) is not None


def same_sha256(first, second):
    # 只比较定长十六进制值。上传名称、票据路径和原始日志字节仍须精确匹配。
    return is_sha256(first) and is_sha256(second) and first.lower() == second.lower()


def valid_upload_date(value):
    if not isinstance(value, str):
        return False
    # Python 3.9 的 fromisoformat 只接受 3 或 6 位小数秒。先完整校验小数和时区，
    # 再检查日历及整秒是否有效，不改写存档中的原始时间。
    parts = re.fullmatch(r"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d)(?:\.\d+)?(Z|[+-]\d\d:[0-5]\d)", value, re.ASCII)
    if not parts:
        return False
    try:
        datetime.fromisoformat(parts[1] + parts[2].replace("Z", "+00:00"))
    except ValueError:
        return False
    return True


def document(path):
    def invalid(value):
        raise ValueError(f"{path.name} 含非法 JSON 数值 {value}")

    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, f"{path.name} 含重复字段 {key}")
            result[key] = value
        return result

    require(path.is_file() and not path.is_symlink(), f"缺少原始文件或路径为链接 {path}")
    raw = path.read_bytes()
    data = json.loads(raw, object_pairs_hook=unique, parse_constant=invalid)
    require(isinstance(data, dict), f"{path.name} 需要 JSON 对象")
    return data, hashlib.sha256(raw).hexdigest()


def check_log(submission, log):
    """核对本次上传身份和服务端问题。裸状态查询缺少这些证据。"""
    job, name = submission.get("id"), submission.get("name")
    logged = log.get("jobId")
    require(isinstance(job, str) and isinstance(logged, str) and job.lower() == logged.lower() == str(UUID(job)),
            "Apple 提交编号不匹配")
    require(isinstance(name, str) and name and Path(name).name == name and name == log.get("archiveFilename"),
            "Apple 回执的上传文件名不匹配")
    require(same_sha256(submission.get("sha256"), log.get("sha256")),
            "Apple 回执与装订前的上传 SHA-256 不匹配")
    require(type(log.get("logFormatVersion")) is int and log["logFormatVersion"] == 1,
            "缺少 Apple 原始日志或日志格式未知")
    require("issues" in log and (log["issues"] is None or isinstance(log["issues"], list)),
            "Apple 回执缺少有效的 issues 字段")
    if log["issues"]:
        details = []
        for issue in log["issues"]:
            require(isinstance(issue, dict), "Apple 回执中的问题记录无效")
            message = str(issue.get("message"))
            label = "无法解包 " if "could not be unpacked" in message.casefold() else ""
            details.append(f"{issue.get('severity')} {label}{issue.get('path')} {message}")
        raise ValueError(f"Apple 公证 {job}（{log.get('status')}）存在未解决的问题\n" + "\n".join(details))
    require(log.get("status") == "Accepted" and type(log.get("statusCode")) is int
            and log["statusCode"] == 0 and log.get("statusSummary") == "Ready for distribution",
            f"Apple 未确认可分发 {job}，状态 {log.get('status')}，代码 {log.get('statusCode')}")
    require(valid_upload_date(log.get("uploadDate")), "Apple 回执缺少有效的上传时间")
    require(isinstance(log.get("ticketContents"), list) and log["ticketContents"],
            "Apple 回执缺少有效的票据内容")


def tickets(log, dmg):
    """保留每一条签名记录的出现次数。DMG 外层只有自身签名，没有 CPU 架构。"""
    name = log["archiveFilename"]
    require(name.endswith(".dmg" if dmg else ".zip"), "公证提交类型不匹配")
    prefix = name + "/"
    entries = Counter()
    outer = ""
    for row in log["ticketContents"]:
        require(isinstance(row, dict) and row.get("digestAlgorithm") == "SHA-256",
                "Apple 票据项缺少 SHA-256 签名摘要")
        path, cdhash = row.get("path"), row.get("cdhash")
        require(isinstance(cdhash, str) and re.fullmatch("[0-9a-fA-F]{40}", cdhash),
                f"Apple 票据的 CDHash 无效 {path}")
        cdhash = cdhash.lower()
        if dmg and path == name:
            require(not outer and "arch" not in row, "DMG 外层票据重复或格式异常")
            outer = cdhash
        else:
            require(isinstance(path, str) and path.startswith(prefix) and row.get("arch") == "arm64",
                    f"Apple 票据路径或架构异常 {path}")
            relative = path[len(prefix):]
            require((relative == APP_NAME or relative.startswith(APP_NAME + "/Contents/"))
                    and Path(relative).as_posix() == relative and ".." not in Path(relative).parts,
                    f"Apple 票据包含非应用路径 {path}")
            entries[relative, cdhash] += 1
    require(not dmg or outer, "缺少 DMG 外层票据")
    # 当前发布布局含 15 个签名程序及 3 个应用目录，历史四组回执均有 28 条应用记录。
    require(sum(entries.values()) == 28 and len(entries) == len({p for p, _ in entries}) == 18
            and len({h for _, h in entries}) == 15, "Apple 票据未完整覆盖 Dunlin 的签名组件")
    return Receipt(log["jobId"].lower(), entries, outer)


def read_receipt(folder, dmg=False):
    require(folder.is_dir() and not folder.is_symlink(), f"缺少公证目录 {folder}")
    submission, _ = document(folder / "submission.json")
    log, actual = document(folder / "apple-log.json")
    check_log(submission, log)
    receipt = tickets(log, dmg)
    require(same_sha256(submission.get("log_sha256"), actual), "Apple 原始回执的留档摘要缺失或发生变化")
    return receipt


def cdhash(path, *options):
    output = subprocess.run(["/usr/bin/codesign", "-d", "--verbose=4", *options, path],
                            text=True, capture_output=True, timeout=30, check=True).stderr
    hashes = re.findall(r"^CDHash=([0-9a-fA-F]{40})$", output, re.M)
    require(len(hashes) == 1, f"无法确定本地签名 CDHash {path}")
    return hashes[0].lower()


def match_app(app, receipt):
    # 以实际程序和 Info.plist 定义的入口为准，不能用 Apple 列出的路径反推本地清单。
    require(app.name == APP_NAME and app.is_dir() and not app.is_symlink(),
            "需要真实的 Dunlin Copilot.app")
    binaries = {}
    bundles = {app: APP_ID, app / "Contents/Helpers/Dunlin Command.app": COMMAND_APP_ID,
               app / "Contents/Helpers/Dunlin Project Command.app": PROJECT_ID}
    for path in app.rglob("*"):
        require(not path.is_symlink(), f"应用内存在链接 {path}")
        if path.is_dir():
            require(path.suffix != ".app" or path in bundles, f"未知内嵌应用 {path}")
            continue
        require(path.is_file(), f"应用内存在特殊文件 {path}")
        with path.open("rb") as source:
            if source.read(4) in magic:
                binaries[path] = cdhash(path, "--arch", "arm64")
    require(len(binaries) == 15, "本地应用的签名组件数量异常")
    local = dict(binaries)
    for bundle, identifier in bundles.items():
        info = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
        require(isinstance(info, dict) and info.get("CFBundleIdentifier") == identifier,
                f"应用标识不匹配 {bundle}")
        name = info.get("CFBundleExecutable")
        require(isinstance(name, str) and name and Path(name).name == name, f"应用入口无效 {bundle}")
        program = bundle / "Contents/MacOS" / name
        require(program in binaries, f"缺少签名入口 {program}")
        local[bundle] = binaries[program]
    expected = {(p.relative_to(app.parent).as_posix(), h) for p, h in local.items()}
    require(expected == set(receipt.entries), "Apple 应用票据路径或 CDHash 与本地应用不匹配")
    print("PASS Apple 应用票据与本地 15 个签名组件一致", receipt.job, flush=True)


def match_image_tickets(image, app, volume):
    require(app.job != volume.job and app.entries == volume.entries,
            "DMG 内层票据与应用票据的路径、CDHash 或出现次数不匹配")
    require(cdhash(image) == volume.outer, "Apple 外层票据与本地 DMG 签名不匹配")


def match_image(image, app_folder, dmg_folder):
    # 即使两份都有问题，也应一次列出两次提交的错误。任何问题均阻止后续挂载。
    results = []
    errors = []
    for label, folder, dmg in (("应用", app_folder, False), ("DMG", dmg_folder, True)):
        try:
            results.append(read_receipt(folder, dmg))
        except (ValueError, OSError) as exc:
            errors.append(f"{label}公证检查失败，{exc}")
    require(not errors, "\n".join(errors))
    app, volume = results
    match_image_tickets(image, app, volume)
    print("PASS Apple 两份回执无问题，DMG 外层签名和内层票据一致", app.job, volume.job, flush=True)
    return app


def collect(archive, job, profile, output, *, app=None, app_notary=None, staple=False):
    """只查询一次明确指定的提交，保留警告和失败原文，禁止覆盖历史目录。"""
    require((app is None) != (app_notary is None), "应用及 DMG 公证参数不能混用")
    require(archive.is_file() and not archive.is_symlink()
            and archive.suffix == (".zip" if app else ".dmg"), "需要实际提交的 ZIP 或已签名 DMG")
    require(not any(p.endswith(".app") for p in output.resolve().parts), "公证记录必须保存在应用外")
    job = str(UUID(job))
    record = dict(id=job, name=archive.name, sha256=digest(archive))
    output.mkdir(mode=0o700)
    result = subprocess.run(["/usr/bin/xcrun", "notarytool", "log", job, "--keychain-profile", profile],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, timeout=180, check=True)
    with (output / "apple-log.json").open("xb") as stream:
        stream.write(result.stdout)
    require(digest(archive) == record["sha256"], "取回公证日志期间上传文件已改变")
    record["log_sha256"] = hashlib.sha256(result.stdout).hexdigest()
    with (output / "submission.json").open("x") as stream:
        json.dump(record, stream, indent=2)
    if app:
        match_app(app, read_receipt(output))
    else:
        match_image(archive, app_notary, output)
    if staple:
        # 把装订置于同一检查路径末尾，避免调用方忽略检查命令的非零退出码。
        # 仅装订进程使用分发权限，日志目录仍属当前用户私有。
        target = app if app else archive
        verify = ["/usr/bin/codesign", "--verify", "--strict"]
        if app:
            verify.append("--deep")
        else:
            require(archive.stat().st_nlink == 1, "拒绝原位装订有硬链接的 DMG")
        subprocess.run([*verify, target], stdin=subprocess.DEVNULL, check=True, timeout=180)
        require(digest(archive) == record["sha256"], "装订前上传文件已改变")
        subprocess.run(["/usr/bin/xcrun", "stapler", "staple", target], stdin=subprocess.DEVNULL,
                       check=True, timeout=180, umask=0o022)
    print("PASS 上传文件与 Apple 原始回执一致" + ("，已装订" if staple else ""), job, record["sha256"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("archive", type=Path, help="装订前的原始上传文件")
    parser.add_argument("job", help="本次提交编号")
    parser.add_argument("output", type=Path, help="新建的独立公证目录")
    parser.add_argument("--keychain-profile", required=True)
    parser.add_argument("--staple", action="store_true", help="所有检查通过后原位装订应用或 DMG")
    stage = parser.add_mutually_exclusive_group(required=True)
    stage.add_argument("--app", type=Path, help="ZIP 对应的已签名应用")
    stage.add_argument("--app-notary", type=Path, help="DMG 内层应用的公证目录")
    args = parser.parse_args()
    try:
        collect(args.archive, args.job, args.keychain_profile, args.output,
                app=args.app, app_notary=args.app_notary, staple=args.staple)
    except (OSError, ValueError, subprocess.SubprocessError, plistlib.InvalidFileException) as exc:
        sys.exit(f"停止分发，公证或装订失败，{exc}")
