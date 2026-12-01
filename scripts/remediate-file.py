#!/usr/bin/env python3
"""Interactive host-side quarantine or replacement of one operator-selected file."""
import argparse
import hashlib
import os
from pathlib import Path
import secrets
import stat
import sys
import tempfile


def identity(st):
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns


def inspect_file(path):
    before = path.lstat()
    if not stat.S_ISREG(before.st_mode) or before.st_nlink != 1:
        raise ValueError("需要无硬链接的普通文件")
    if getattr(before, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError("拒绝重解析点")
    with path.open("rb") as stream:
        if identity(os.fstat(stream.fileno())) != identity(before):
            raise ValueError("文件身份已改变")
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(131072), b""):
            digest.update(chunk)
        if identity(os.fstat(stream.fileno())) != identity(before):
            raise ValueError("文件在读取时改变")
    return identity(before), digest.hexdigest()


def remediate(target, source, console):
    # Resolve the parent only. Resolving the leaf would follow a symlink.
    target = target.parent.resolve(strict=True) / target.name
    if not target.name.isprintable():
        raise ValueError("拒绝包含控制字符的文件名")
    original = inspect_file(target)
    replacement = inspect_file(source) if source else None
    if replacement and original[0][:2] == replacement[0][:2]:
        raise ValueError("目标和替换源相同")
    challenge = secrets.token_hex(4)
    console.write("目标 " + ascii(str(target)) + "\nSHA-256 " + original[1] + "\n")
    if source:
        console.write("替换源 " + ascii(str(source.absolute())) + "\nSHA-256 " + replacement[1] + "\n")
    console.write("风险：将从原路径移走此文件，依赖它的程序可能停止工作。"
                  + ("随后放入指定替换文件。\n" if source else "\n"))
    console.write("仅授权本次操作，请输入 " + challenge + "：")
    console.flush()
    if console.readline().strip() != challenge:
        return False
    if inspect_file(target) != original:
        raise ValueError("授权后的目标已改变")
    folder = Path(tempfile.mkdtemp(prefix=".dunlin-quarantine-", dir=target.parent))
    backup = folder / "original"
    staged = folder / "replacement"
    moved = False
    try:
        if os.name == "posix" and os.stat(folder).st_mode & 0o077:
            raise ValueError("隔离目录权限异常")
        if source:
            with source.open("rb") as inp, staged.open("xb") as out:
                for chunk in iter(lambda: inp.read(131072), b""):
                    out.write(chunk)
                out.flush()
                os.fsync(out.fileno())
            if inspect_file(staged)[1] != replacement[1]:
                raise ValueError("替换内容已改变")
        os.rename(target, backup)
        moved = True
        if inspect_file(backup) != original:
            raise ValueError("移入隔离区的文件与授权身份不符")
        if source:
            # Publish without overwriting a concurrent writer.
            os.link(staged, target)
        console.write("\n原文件保存在 " + ascii(str(backup)) + "\n")
        return True
    except BaseException:
        if moved:
            try:
                os.link(backup, target)
            except OSError:
                console.write("\n请核对隔离文件 " + ascii(str(backup)) + "\n")
        raise
    finally:
        if staged.exists():
            staged.unlink()
        if not moved:
            folder.rmdir()


class Terminal:
    def __init__(self, reader, writer):
        self.readline = reader.readline
        self.write = writer.write
        self.flush = writer.flush


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", type=Path)
    parser.add_argument("--replace-with", type=Path)
    args = parser.parse_args()
    try:
        if os.name == "nt":
            device_in, device_out = "CONIN$", "CONOUT$"
        else:
            device_in = device_out = "/dev/tty"
        with open(device_in, encoding="utf-8") as reader, open(device_out, "w", encoding="utf-8") as writer:
            if not reader.isatty() or not writer.isatty():
                raise ValueError("需要交互式终端")
            sys.exit(0 if remediate(args.target, args.replace_with, Terminal(reader, writer)) else 1)
    except (ValueError, OSError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
