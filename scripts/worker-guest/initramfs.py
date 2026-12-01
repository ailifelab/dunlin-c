"""Encode the regular files, directories and symlinks in a Linux initramfs."""
import gzip
import os
from pathlib import Path
import shutil
import stat
import struct
import sys


def add(archive, inode, name, mode, size, source=None, target=b""):
    fields = (inode, mode, 0, 0, 1, 0, size, 0, 0, 0, 0, len(name), 0)
    archive.write(b"070701" + b"".join(f"{field:08x}".encode("ascii") for field in fields))
    archive.write(name)
    archive.write(b"\0" * (-(110 + len(name)) % 4))
    if source is None:
        archive.write(target)
    else:
        with source.open("rb") as stream:
            shutil.copyfileobj(stream, archive)
    archive.write(b"\0" * (-size % 4))


def pack(archive, root):
    # Each path receives its own inode. Package hardlinks are expanded into
    # regular files, so inode numbers from the staging filesystem never leak in.
    paths = sorted(root.rglob("*"))
    for inode, path in enumerate(paths, 1):
        name = os.fsencode(path.relative_to(root)) + b"\0"
        info = path.lstat()
        mode = info.st_mode
        if mode & (stat.S_ISUID | stat.S_ISGID):
            mode &= ~(stat.S_ISUID | stat.S_ISGID)
        if stat.S_ISREG(mode):
            add(archive, inode, name, mode, info.st_size, source=path)
        elif stat.S_ISLNK(mode):
            target = os.fsencode(os.readlink(path))
            add(archive, inode, name, mode, len(target), target=target)
        elif stat.S_ISDIR(mode):
            add(archive, inode, name, mode, 0)
        else:
            raise ValueError(f"unexpected guest filesystem entry: {name!r}")
    add(archive, len(paths) + 1, b"TRAILER!!!\0", 0, 0)


if __name__ == "__main__":
    root, image, output = map(Path, sys.argv[1:])
    data = image.read_bytes()
    offset, length = struct.unpack_from("<II", data, 8)
    kernel = gzip.decompress(data[offset:offset + length])
    if kernel[56:60] != b"ARMd":
        raise ValueError("expected a Linux ARM64 kernel image")
    (output / "kernel").write_bytes(kernel)
    with (output / "initramfs.gz").open("wb") as stream:
        with gzip.GzipFile(filename="", mode="wb", fileobj=stream, mtime=0) as archive:
            pack(archive, root)
